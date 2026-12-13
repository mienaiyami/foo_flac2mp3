#include "stdafx.h"
#include "flac2mp3.h"
#include <helpers/input_helpers.h>

#pragma comment(lib, "shlwapi.lib")

namespace fs = std::filesystem;

// Test builds trace to %TEMP%\foo_flac2mp3_trace.log; release builds compile this away.
#ifdef FLAC2MP3_TEST
void flac2mp3::Trace(const char* msg) {
	wchar_t dir[MAX_PATH + 1];
	GetTempPathW(MAX_PATH + 1, dir);
	FILE* f = nullptr;
	if (_wfopen_s(&f, (std::wstring(dir) + L"foo_flac2mp3_trace.log").c_str(), L"ab") == 0 && f) { fprintf(f, "%s\n", msg); fclose(f); }
}
#endif

namespace flac2mp3 {
namespace {

std::wstring Wide(const char* s) { return std::wstring(pfc::stringcvt::string_wide_from_utf8(s).get_ptr()); }
pfc::string8 Utf8(const std::wstring& s) { return pfc::string8(pfc::stringcvt::string_utf8_from_wide(s.c_str()).get_ptr()); }

bool EndsWithI(const std::wstring& s, const wchar_t* suffix) {
	const size_t n = wcslen(suffix);
	return s.size() >= n && _wcsicmp(s.c_str() + s.size() - n, suffix) == 0;
}

// Case-insensitive key for comparing absolute Windows paths.
std::wstring PathKey(const fs::path& p) {
	std::wstring s = p.lexically_normal().wstring();
	if (!s.empty()) CharLowerBuffW(s.data(), static_cast<DWORD>(s.size()));
	return s;
}

const wchar_t* LameArgs(Quality q) {
	switch (q) {
	case Quality::CBR320: return L"-b 320";
	case Quality::V0: return L"-V 0";
	case Quality::V1: return L"-V 1";
	default: return L"-V 2";
	}
}

pfc::string8 Win32Message(const char* what, const std::wstring& path) {
	const DWORD err = GetLastError();
	return PFC_string_formatter() << what << " " << Utf8(path).c_str() << " (Windows error " << static_cast<unsigned>(err) << ")";
}

// lame.exe: configured path, else PATH (as foobar2000 sees it), else <foobar2000>\encoders.
std::wstring FindLame(const pfc::string8& configured) {
	if (!configured.is_empty()) {
		std::wstring p = Wide(configured);
		if (GetFileAttributesW(p.c_str()) == INVALID_FILE_ATTRIBUTES) throw pfc::exception(PFC_string_formatter() << "lame.exe not found at " << configured);
		return p;
	}
	std::wstring buf(32768, L'\0');
	if (DWORD n = SearchPathW(nullptr, L"lame.exe", nullptr, static_cast<DWORD>(buf.size()), buf.data(), nullptr)) return buf.substr(0, n);
	const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
	fs::path p = fs::path(buf.substr(0, n)).parent_path() / L"encoders" / L"lame.exe";
	if (fs::exists(p)) return p.wstring();
	throw pfc::exception("lame.exe not found on PATH or in foobar2000\\encoders. Set its path in Preferences > Tools > FLAC to MP3.");
}

// Temp WAV/MP3/log files for one track; removed when the job ends.
struct TempFiles {
	std::wstring wav, mp3, log;
	TempFiles() {
		static std::atomic<unsigned> counter{ 0 };
		wchar_t dir[MAX_PATH + 1];
		GetTempPathW(MAX_PATH + 1, dir);
		const std::wstring base = std::wstring(dir) + L"foo_flac2mp3_" + std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(counter++);
		wav = base + L".wav"; mp3 = base + L".mp3"; log = base + L".log";
	}
	~TempFiles() { DeleteFileW(wav.c_str()); DeleteFileW(mp3.c_str()); DeleteFileW(log.c_str()); }
};

// PCM WAV writer; sizes are patched into the header when finished.
class WavFile {
public:
	explicit WavFile(const std::wstring& path) {
		if (_wfopen_s(&m_f, path.c_str(), L"wb") != 0 || !m_f) throw pfc::exception("Cannot create temporary WAV file");
	}
	~WavFile() { if (m_f) fclose(m_f); }

	void begin(uint32_t rate, uint16_t channels, uint16_t bps) {
		m_rate = rate; m_channels = channels; m_bps = bps;
		writeHeader();
	}
	void write(const void* data, size_t bytes) {
		if (fwrite(data, 1, bytes, m_f) != bytes) throw pfc::exception("Writing the temporary WAV file failed (disk full?)");
		m_dataBytes += bytes;
	}
	void finish() {
		if (m_dataBytes > 0xFFFFFFFFull - 36) throw pfc::exception("Track too long for a WAV intermediate (over 4 GB)");
		fseek(m_f, 0, SEEK_SET);
		writeHeader();
		if (fclose(m_f) != 0) { m_f = nullptr; throw pfc::exception("Closing the temporary WAV file failed"); }
		m_f = nullptr;
	}

private:
	void writeHeader() {
		uint8_t h[44];
		auto put32 = [&](int o, uint32_t v) { for (int i = 0; i < 4; ++i) h[o + i] = static_cast<uint8_t>(v >> (8 * i)); };
		auto put16 = [&](int o, uint16_t v) { h[o] = static_cast<uint8_t>(v); h[o + 1] = static_cast<uint8_t>(v >> 8); };
		const uint16_t blockAlign = static_cast<uint16_t>(m_channels * m_bps / 8);
		memcpy(h, "RIFF", 4); put32(4, static_cast<uint32_t>(36 + m_dataBytes)); memcpy(h + 8, "WAVE", 4);
		memcpy(h + 12, "fmt ", 4); put32(16, 16); put16(20, 1 /* PCM */); put16(22, m_channels);
		put32(24, m_rate); put32(28, m_rate * blockAlign); put16(32, blockAlign); put16(34, m_bps);
		memcpy(h + 36, "data", 4); put32(40, static_cast<uint32_t>(m_dataBytes));
		if (fwrite(h, 1, sizeof(h), m_f) != sizeof(h)) throw pfc::exception("Writing the temporary WAV file failed");
	}

	FILE* m_f = nullptr;
	uint32_t m_rate = 0;
	uint16_t m_channels = 0, m_bps = 0;
	uint64_t m_dataBytes = 0;
};

// Runs lame.exe hidden, with only its log file inherited; terminates it on abort.
void RunProcess(const std::wstring& exe, const std::wstring& args, const std::wstring& logPath, abort_callback& abort) {
	std::wstring cmd = L"\"" + exe + L"\" " + args;

	SECURITY_ATTRIBUTES sa{ sizeof(sa), nullptr, TRUE };
	HANDLE log = CreateFileW(logPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE, &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, nullptr);
	if (log == INVALID_HANDLE_VALUE) throw pfc::exception(Win32Message("Cannot create", logPath));

	// Restrict inheritance to the log handle so parallel jobs don't leak handles into each other's lame.exe.
	SIZE_T attrSize = 0;
	InitializeProcThreadAttributeList(nullptr, 1, 0, &attrSize);
	std::vector<char> attrBuf(attrSize);
	auto attrs = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrBuf.data());
	InitializeProcThreadAttributeList(attrs, 1, 0, &attrSize);
	UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &log, sizeof(HANDLE), nullptr, nullptr);

	STARTUPINFOEXW si{};
	si.StartupInfo.cb = sizeof(si);
	si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
	si.StartupInfo.hStdOutput = log;
	si.StartupInfo.hStdError = log;
	si.lpAttributeList = attrs;

	PROCESS_INFORMATION pi{};
	const BOOL started = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE,
		CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr, &si.StartupInfo, &pi);
	const DWORD startErr = GetLastError();
	DeleteProcThreadAttributeList(attrs);
	CloseHandle(log);
	if (!started) throw pfc::exception(PFC_string_formatter() << "Cannot start lame.exe (Windows error " << static_cast<unsigned>(startErr) << ")");
	CloseHandle(pi.hThread);

	while (WaitForSingleObject(pi.hProcess, 100) == WAIT_TIMEOUT) {
		if (abort.is_aborting()) {
			TerminateProcess(pi.hProcess, 1);
			WaitForSingleObject(pi.hProcess, 5000);
			CloseHandle(pi.hProcess);
			throw exception_aborted();
		}
	}
	DWORD code = 1;
	GetExitCodeProcess(pi.hProcess, &code);
	CloseHandle(pi.hProcess);
	if (code != 0) {
		std::string text;
		FILE* f = nullptr;
		if (_wfopen_s(&f, logPath.c_str(), L"rb") == 0 && f) {
			char buf[4096]; size_t n;
			while ((n = fread(buf, 1, sizeof(buf), f)) > 0) text.append(buf, n);
			fclose(f);
		}
		for (char& c : text) if (static_cast<unsigned char>(c) < 32 || static_cast<unsigned char>(c) > 126) c = ' ';
		if (text.size() > 300) text = text.substr(text.size() - 300);
		throw pfc::exception(PFC_string_formatter() << "lame.exe failed (exit " << static_cast<unsigned>(code) << "): " << text.c_str());
	}
}

void CopyWriteTime(const std::wstring& from, const std::wstring& to) {
	HANDLE src = CreateFileW(from.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
	if (src == INVALID_HANDLE_VALUE) return;
	FILETIME ft;
	if (GetFileTime(src, nullptr, nullptr, &ft)) {
		HANDLE dst = CreateFileW(to.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
		if (dst != INVALID_HANDLE_VALUE) { SetFileTime(dst, nullptr, nullptr, &ft); CloseHandle(dst); }
	}
	CloseHandle(src);
}

// ---- .m3u / .m3u8 rewrite ------------------------------------------------------

std::string ReadAll(const fs::path& p) {
	HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
	if (h == INVALID_HANDLE_VALUE) throw pfc::exception(Win32Message("Cannot read", p.wstring()));
	LARGE_INTEGER size{};
	GetFileSizeEx(h, &size);
	std::string data(static_cast<size_t>(size.QuadPart), '\0');
	DWORD got = 0;
	const BOOL ok = data.empty() || ReadFile(h, data.data(), static_cast<DWORD>(data.size()), &got, nullptr);
	CloseHandle(h);
	if (!ok) throw pfc::exception(Win32Message("Cannot read", p.wstring()));
	data.resize(got);
	return data;
}

// Opens without CREATE_ALWAYS, which fails on hidden files.
void WriteAll(const fs::path& p, const std::string& data) {
	HANDLE h = CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
	if (h == INVALID_HANDLE_VALUE) throw pfc::exception(Win32Message("Cannot write", p.wstring()));
	DWORD written = 0;
	const BOOL ok = WriteFile(h, data.data(), static_cast<DWORD>(data.size()), &written, nullptr) && SetEndOfFile(h);
	CloseHandle(h);
	if (!ok || written != data.size()) throw pfc::exception(Win32Message("Cannot write", p.wstring()));
}

bool Exists(const std::wstring& path) { return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES; }

uint64_t FileSize(const std::wstring& path) {
	WIN32_FILE_ATTRIBUTE_DATA data;
	if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) return 0;
	return (static_cast<uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
}

// Moves the files to the Recycle Bin in one shell operation and returns which ones are gone.
// A file in use can stop the batch early, so whatever is left is retried one by one.
std::vector<bool> RecycleFiles(const std::vector<std::wstring>& paths) {
	auto recycle = [](const std::vector<const std::wstring*>& batch) {
		std::wstring from;
		for (auto* p : batch) { from += *p; from.push_back(L'\0'); }   // double-NUL-terminated list
		SHFILEOPSTRUCTW op{};
		op.wFunc = FO_DELETE;
		op.pFrom = from.c_str();
		op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;
		SHFileOperationW(&op);
	};
	std::vector<const std::wstring*> all;
	for (auto& p : paths) all.push_back(&p);
	if (!all.empty()) recycle(all);
	std::vector<bool> gone;
	for (auto& p : paths) {
		if (Exists(p)) recycle({ &p });
		gone.push_back(!Exists(p));
	}
	return gone;
}

// ---- report formatting -----------------------------------------------------------------

pfc::string8 FormatSize(uint64_t bytes) {
	char buf[32];
	if (bytes >= 1024ull * 1024 * 1024) sprintf_s(buf, "%.2f GB", bytes / (1024.0 * 1024 * 1024));
	else if (bytes >= 1024ull * 1024) sprintf_s(buf, "%.1f MB", bytes / (1024.0 * 1024));
	else sprintf_s(buf, "%.0f KB", bytes / 1024.0);
	return buf;
}

pfc::string8 FormatElapsed(uint64_t ms) {
	char buf[32];
	if (ms < 60000) sprintf_s(buf, "%.1f s", ms / 1000.0);
	else sprintf_s(buf, "%llu min %02llu s", static_cast<unsigned long long>(ms / 60000), static_cast<unsigned long long>(ms / 1000 % 60));
	return buf;
}

// "75% smaller" / "4% larger", comparing the MP3 against the FLAC.
pfc::string8 FormatChange(uint64_t flacBytes, uint64_t mp3Bytes) {
	if (flacBytes == 0) return "";
	const bool smaller = mp3Bytes <= flacBytes;
	const uint64_t diff = smaller ? flacBytes - mp3Bytes : mp3Bytes - flacBytes;
	return PFC_string_formatter() << static_cast<unsigned>((diff * 100 + flacBytes / 2) / flacBytes) << (smaller ? "% smaller" : "% larger");
}

// Deepest folder that contains every path; empty when they are on different drives.
std::wstring CommonFolder(const std::vector<std::wstring>& paths) {
	if (paths.empty()) return {};
	std::wstring dir = fs::path(paths[0]).parent_path().wstring();
	for (auto& p : paths) {
		for (;;) {
			const bool sep = !dir.empty() && dir.back() == L'\\';
			if (!dir.empty() && p.size() > dir.size() && _wcsnicmp(p.c_str(), dir.c_str(), dir.size()) == 0 && (sep || p[dir.size()] == L'\\')) break;
			const std::wstring parent = fs::path(dir).parent_path().wstring();
			if (dir.empty() || parent == dir) return {};
			dir = parent;
		}
	}
	return dir;
}

pfc::string8 RelativeTo(const std::wstring& path, const std::wstring& base) {
	if (base.empty()) return Utf8(path);
	return Utf8(path.substr(base.size() + (base.back() == L'\\' ? 0 : 1)));
}

// ---- playlists -------------------------------------------------------------------------

// A FLAC/MP3 pair being settled: playlists switch from `remove` to `keep`, then `remove` is deleted.
struct Swap {
	std::wstring remove, keep;   // native paths
	metadb_handle_ptr keepHandle;
	uint64_t removeBytes = 0, keepBytes = 0;
	bool removed = false;
};

// Resolves an .m3u entry (path or file: URL, relative to the playlist's folder) to a PathKey; empty for non-local entries.
std::wstring EntryKey(std::wstring entry, const fs::path& dir) {
	if (_wcsnicmp(entry.c_str(), L"file:", 5) == 0) {
		std::wstring buf(32768, L'\0');
		DWORD n = static_cast<DWORD>(buf.size());
		if (FAILED(PathCreateFromUrlW(entry.c_str(), buf.data(), &n, 0))) return {};
		entry = buf.substr(0, n);
	} else if (entry.find(L"://") != std::wstring::npos) {
		return {};
	}
	fs::path p(entry);
	if (p.is_relative()) p = dir / p;
	return PathKey(p);
}

struct M3uChange { int switched = 0, removed = 0; };

// Points entries for each swapped file at the file that is kept, keeping each entry's relative/absolute form,
// the encoding, BOM and line endings. An entry whose kept file is already listed is removed instead, with its
// #EXTINF line, so the list doesn't end up with the same track twice.
M3uChange RewriteM3u(const fs::path& playlist, const std::map<std::wstring, std::wstring>& swaps, bool keepBackup) {
	const std::string bytes = ReadAll(playlist);
	const bool bom = bytes.size() >= 3 && static_cast<unsigned char>(bytes[0]) == 0xEF && static_cast<unsigned char>(bytes[1]) == 0xBB && static_cast<unsigned char>(bytes[2]) == 0xBF;
	const char* body = bytes.data() + (bom ? 3 : 0);
	const int bodyLen = static_cast<int>(bytes.size() - (bom ? 3 : 0));
	if (bodyLen == 0) return {};

	UINT cp = CP_UTF8;
	if (!bom && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, body, bodyLen, nullptr, 0) == 0) cp = CP_ACP;
	std::wstring text(MultiByteToWideChar(cp, 0, body, bodyLen, nullptr, 0), L'\0');
	MultiByteToWideChar(cp, 0, body, bodyLen, text.data(), static_cast<int>(text.size()));

	struct Line { std::wstring text, eol, key; size_t entryEnd = 0; bool drop = false; };
	std::vector<Line> lines;
	std::set<std::wstring> listed;
	const fs::path dir = playlist.parent_path();
	for (size_t pos = 0; pos < text.size();) {
		size_t eol = text.find_first_of(L"\r\n", pos);
		if (eol == std::wstring::npos) eol = text.size();
		size_t next = eol;
		if (next < text.size()) next += (text[next] == L'\r' && next + 1 < text.size() && text[next + 1] == L'\n') ? 2 : 1;
		Line line{ text.substr(pos, eol - pos), text.substr(eol, next - eol) };
		const size_t b = line.text.find_first_not_of(L" \t");
		if (b != std::wstring::npos && line.text[b] != L'#') {
			line.entryEnd = line.text.find_last_not_of(L" \t") + 1;
			line.key = EntryKey(line.text.substr(b, line.entryEnd - b), dir);
			if (!line.key.empty()) listed.insert(line.key);
		}
		lines.push_back(std::move(line));
		pos = next;
	}

	M3uChange change;
	for (size_t i = 0; i < lines.size(); ++i) {
		Line& line = lines[i];
		if (line.key.empty()) continue;
		auto found = swaps.find(line.key);
		if (found == swaps.end()) continue;
		if (listed.count(found->second)) {
			line.drop = true;
			if (i > 0) {
				const std::wstring& prev = lines[i - 1].text;
				const size_t b = prev.find_first_not_of(L" \t");
				if (b != std::wstring::npos && _wcsnicmp(prev.c_str() + b, L"#EXTINF", 7) == 0) lines[i - 1].drop = true;
			}
			++change.removed;
		} else {
			// Same folder and name, so only the extension changes.
			const size_t dot = line.text.find_last_of(L'.', line.entryEnd - 1);
			line.text = line.text.substr(0, dot) + fs::path(found->second).extension().wstring() + line.text.substr(line.entryEnd);
			++change.switched;
		}
	}
	if (change.switched == 0 && change.removed == 0) return {};

	std::wstring out;
	out.reserve(text.size());
	for (auto& line : lines) if (!line.drop) { out += line.text; out += line.eol; }

	std::string encoded(WideCharToMultiByte(cp, 0, out.data(), static_cast<int>(out.size()), nullptr, 0, nullptr, nullptr), '\0');
	WideCharToMultiByte(cp, 0, out.data(), static_cast<int>(out.size()), encoded.data(), static_cast<int>(encoded.size()), nullptr, nullptr);
	if (bom) encoded.insert(0, "\xEF\xBB\xBF");

	if (keepBackup) {
		const std::wstring bak = playlist.wstring() + L".bak";
		if (!CopyFileW(playlist.c_str(), bak.c_str(), FALSE)) throw pfc::exception(Win32Message("Cannot create backup", bak));
	}
	WriteAll(playlist, encoded);
	return change;
}

// Scans root for .m3u/.m3u8 files, skipping dot-folders (hidden tool/versioning folders).
void UpdateM3uFiles(const std::wstring& root, const std::vector<Swap>& swaps, bool keepBackup, std::vector<pfc::string8>& log, abort_callback& abort) {
	std::map<std::wstring, std::wstring> keys;   // PathKey(remove) -> PathKey(keep)
	for (auto& s : swaps) keys[PathKey(s.remove)] = PathKey(s.keep);

	std::error_code ec;
	fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
	if (ec) { log.push_back(PFC_string_formatter() << "FAIL  cannot scan main folder " << Utf8(root).c_str()); return; }
	for (; it != end && !abort.is_aborting(); it.increment(ec)) {
		if (ec) { log.push_back(PFC_string_formatter() << "FAIL  scanning stopped: " << ec.message().c_str()); break; }
		const std::wstring name = it->path().filename().wstring();
		if (it->is_directory(ec)) {
			if (!name.empty() && name[0] == L'.') it.disable_recursion_pending();
			continue;
		}
		if (!EndsWithI(name, L".m3u") && !EndsWithI(name, L".m3u8")) continue;
		try {
			const M3uChange c = RewriteM3u(it->path(), keys, keepBackup);
			if (c.switched || c.removed) {
				pfc::string_formatter line;
				line << "  " << Utf8(it->path().wstring()).c_str() << ":";
				if (c.switched) line << " " << c.switched << " switched";
				if (c.removed) line << (c.switched ? "," : "") << " " << c.removed << " removed (the kept file was already listed)";
				if (keepBackup) line << ", .bak kept";
				log.push_back(line);
			}
		} catch (std::exception const& e) {
			log.push_back(PFC_string_formatter() << "  FAIL " << Utf8(it->path().wstring()).c_str() << ": " << e.what());
		}
	}
}

// PathKey of the file behind a playlist entry, whichever scheme foobar2000 stores it under
// (file://, or file-relative:// in portable installs). Handles are not compared directly for that reason.
std::wstring HandleKey(const metadb_handle_ptr& h) {
	pfc::string8 native;
	if (!filesystem::g_get_native_path(h->get_path(), native)) return {};
	return PathKey(fs::path(Wide(native)));
}

// Main thread. In every foobar2000 playlist, entries for `remove` become `keep` in the same position; where `keep`
// is already in that playlist the entry is removed instead. One undo step per playlist.
void SwapInPlaylists(const std::vector<Swap>& swaps, const char* keptKind, std::vector<pfc::string8>& log) {
	struct Target { std::wstring key; metadb_handle_ptr handle; };
	std::map<std::wstring, Target> to;   // PathKey(remove) -> keep
	for (auto& s : swaps) to[PathKey(s.remove)] = { PathKey(s.keep), s.keepHandle };
	auto pm = playlist_manager::get();
	for (size_t p = 0; p < pm->get_playlist_count(); ++p) {
		metadb_handle_list items;
		pm->playlist_get_all_items(p, items);
		std::vector<std::wstring> keys(items.get_count());
		std::set<std::wstring> present;
		for (size_t i = 0; i < items.get_count(); ++i) present.insert(keys[i] = HandleKey(items[i]));

		std::vector<std::pair<size_t, metadb_handle_ptr>> replace;
		pfc::bit_array_bittable removeMask(items.get_count());
		size_t removeCount = 0;
		for (size_t i = 0; i < items.get_count(); ++i) {
			auto found = to.find(keys[i]);
			if (found == to.end()) continue;
			if (present.count(found->second.key)) { removeMask.set(i, true); ++removeCount; }
			else replace.emplace_back(i, found->second.handle);
		}
		if (replace.empty() && removeCount == 0) continue;

		pfc::string8 name;
		pm->playlist_get_name(p, name);
		const t_uint32 lock = pm->playlist_lock_get_filter_mask(p);
		if ((!replace.empty() && (lock & playlist_lock::filter_replace)) || (removeCount && (lock & playlist_lock::filter_remove))) {
			log.push_back(PFC_string_formatter() << "  \"" << name << "\" is locked; " << replace.size() + removeCount << " entries left unchanged");
			continue;
		}
		pm->playlist_undo_backup(p);
		for (auto& [index, handle] : replace) pm->playlist_replace_item(p, index, handle);
		if (removeCount) pm->playlist_remove_items(p, removeMask);

		pfc::string_formatter line;
		line << "  \"" << name << "\":";
		if (!replace.empty()) line << " " << replace.size() << " switched to " << keptKind;
		if (removeCount) line << (replace.empty() ? "" : ",") << " " << removeCount << " removed (the " << keptKind << " was already listed)";
		log.push_back(line);
	}
}

// Main thread. Test mode: in every foobar2000 playlist holding a converted FLAC, the MP3 goes right after it
// (unless that playlist already has the MP3). One undo step per playlist.
struct AddedMp3 { std::wstring key; metadb_handle_ptr handle; };
void AddAfterFlac(const std::map<std::wstring, AddedMp3>& mp3For, std::vector<pfc::string8>& log) {
	auto pm = playlist_manager::get();
	for (size_t p = 0; p < pm->get_playlist_count(); ++p) {
		metadb_handle_list items;
		pm->playlist_get_all_items(p, items);
		std::vector<std::wstring> keys(items.get_count());
		std::set<std::wstring> present;
		for (size_t i = 0; i < items.get_count(); ++i) present.insert(keys[i] = HandleKey(items[i]));

		std::vector<std::pair<size_t, metadb_handle_ptr>> inserts;   // position, MP3
		for (size_t i = 0; i < items.get_count(); ++i) {
			auto found = mp3For.find(keys[i]);
			if (found == mp3For.end() || !present.insert(found->second.key).second) continue;
			inserts.emplace_back(i + 1, found->second.handle);
		}
		if (inserts.empty()) continue;
		if (pm->playlist_lock_get_filter_mask(p) & playlist_lock::filter_add) continue;   // autoplaylists etc.

		pfc::string8 name;
		pm->playlist_get_name(p, name);
		pm->playlist_undo_backup(p);
		for (auto it = inserts.rbegin(); it != inserts.rend(); ++it) {   // back to front keeps earlier positions valid
			metadb_handle_list one;
			one.add_item(it->second);
			pm->playlist_insert_items(p, it->first, one, pfc::bit_array_false());
		}
		log.push_back(PFC_string_formatter() << "  \"" << name << "\": " << inserts.size() << " MP3 added after their FLAC");
	}
}

// ---- conversion ----------------------------------------------------------------------

struct Job {
	enum class Status { Pending, Ok, Skipped, Failed, Cancelled };
	metadb_handle_ptr handle;
	std::wstring src, dest;
	Status status = Status::Pending;
	pfc::string8 message;
	uint64_t srcBytes = 0, destBytes = 0, audioBytes = 0;   // audioBytes: lame's output before tags and art
	double seconds = 0;
	int swap = -1;   // index into the task's swaps once the FLAC is scheduled for replacement
};

void ConvertOne(Job& job, const Settings& s, const std::wstring& lame, Quality q, abort_callback& abort) {
	if (!s.overwrite && Exists(job.dest)) {
		job.status = Job::Status::Skipped;
		job.message = "MP3 already exists (Overwrite is off)";
		return;
	}
	job.srcBytes = FileSize(job.src);
	TempFiles tmp;

	// 1. Decode to a temp WAV with foobar2000's own decoder; keep the source's tags.
	file_info_impl info;
	{
		input_helper input;
		input.open(nullptr, job.handle, input_flag_no_seeking | input_flag_no_looping | input_flag_simpledecode, abort);
		input.get_info(job.handle->get_subsong_index(), info, abort);
		job.seconds = info.get_length();
		const uint16_t bps = info.info_get_decoded_bps() > 16 ? 24 : 16;

		WavFile wav(tmp.wav);
		audio_chunk_impl_temporary chunk;
		mem_block_container_impl pcm;
		uint32_t rate = 0, channels = 0;
		while (input.run(chunk, abort)) {
			if (rate == 0) {
				rate = chunk.get_sample_rate();
				channels = chunk.get_channels();
				if (channels > 2) throw pfc::exception("more than 2 channels; LAME only encodes mono/stereo");
				wav.begin(rate, static_cast<uint16_t>(channels), bps);
			} else if (chunk.get_sample_rate() != rate || chunk.get_channels() != channels) {
				throw pfc::exception("sample rate or channel count changes mid-track");
			}
			chunk.toFixedPoint(pcm, bps, bps);
			wav.write(pcm.get_ptr(), pcm.get_size());
		}
		if (rate == 0) throw pfc::exception("no audio decoded");
		wav.finish();
	}

	// Embedded pictures, one per type foobar2000 knows (front, back, disc, icon, artist).
	std::vector<std::pair<GUID, album_art_data::ptr>> art;
	try {
		auto extractor = album_art_extractor::g_open(nullptr, job.handle->get_path(), abort);
		for (size_t i = 0; i < album_art_ids::num_types(); ++i) {
			const GUID id = album_art_ids::query_type(i);
			album_art_data::ptr data;
			if (extractor->query(id, data, abort)) art.emplace_back(id, data);
		}
	} catch (exception_aborted const&) { throw; } catch (std::exception const&) { /* no embedded art */ }

	// 2. Encode.
	std::wstring args = std::wstring(L"-S --noreplaygain ") + LameArgs(q) + L" \"" + tmp.wav + L"\" \"" + tmp.mp3 + L"\"";
	RunProcess(lame, args, tmp.log, abort);
	DeleteFileW(tmp.wav.c_str());
	job.audioBytes = FileSize(tmp.mp3);

	// 3. Tags and art, written by foobar2000's own MP3 tag writer (same result as its Converter).
	const pfc::string8 mp3Path = PFC_string_formatter() << "file://" << Utf8(tmp.mp3).c_str();
	{
		file_info_impl out;
		out.copy_meta(info);
		out.set_replaygain(info.get_replaygain());
		input_info_writer::ptr writer;
		input_entry::g_open_for_info_write(writer, nullptr, mp3Path, abort);
		writer->set_info(0, out, abort);
		writer->commit(abort);
	}
	if (!art.empty()) {
		auto editor = album_art_editor::g_open(nullptr, mp3Path, abort);
		for (auto& [id, data] : art) editor->set(id, data, abort);
		editor->commit(abort);
	}

	// 4. Into place: copy next to the source as .mp3.tmp, then rename over any existing MP3.
	const std::wstring destTmp = job.dest + L".tmp";
	if (!MoveFileExW(tmp.mp3.c_str(), destTmp.c_str(), MOVEFILE_COPY_ALLOWED | MOVEFILE_REPLACE_EXISTING))
		throw pfc::exception(Win32Message("Cannot write", destTmp));
	if (!MoveFileExW(destTmp.c_str(), job.dest.c_str(), MOVEFILE_REPLACE_EXISTING)) {
		pfc::string8 msg = Win32Message("Cannot replace (file in use?)", job.dest);
		DeleteFileW(destTmp.c_str());
		throw pfc::exception(msg);
	}
	CopyWriteTime(job.src, job.dest);
	job.destBytes = FileSize(job.dest);
	job.status = Job::Status::Ok;
}

// One run of a context-menu command, from the worker thread to the report.
//   Convert (Test/Replace): convert every track in parallel. Replace then settles the converted ones like Keep MP3.
//   Keep MP3 / Keep FLAC: settle FLAC/MP3 pairs that already exist.
// Settling happens only after every track is processed, in this order: .m3u/.m3u8 files (worker thread),
// foobar2000 playlists (main thread), and last the deletion. Cancel skips settling entirely, so nothing is deleted.
class Task : public threaded_process_callback {
public:
	enum class Kind { Convert, KeepMp3, KeepFlac };

	Task(Kind kind, Settings settings, std::vector<pfc::string8>&& notes) : m_kind(kind), m_settings(std::move(settings)), m_notes(std::move(notes)) {}

	static service_ptr_t<Task> Convert(std::vector<Job>&& jobs, Quality quality, Mode mode, Settings settings, std::vector<pfc::string8>&& notes) {
		auto task = fb2k::service_new<Task>(Kind::Convert, std::move(settings), std::move(notes));
		task->m_jobs = std::move(jobs);
		task->m_quality = quality;
		task->m_mode = mode;
		return task;
	}

	static service_ptr_t<Task> Settle(Keep keep, std::vector<Swap>&& swaps, size_t skipped, Settings settings, std::vector<pfc::string8>&& notes) {
		auto task = fb2k::service_new<Task>(keep == Keep::Mp3 ? Kind::KeepMp3 : Kind::KeepFlac, std::move(settings), std::move(notes));
		task->m_swaps = std::move(swaps);
		task->m_skipped = skipped;
		return task;
	}

	void on_init(ctx_t) override {}

	void run(threaded_process_status& status, abort_callback& abort) override {
		m_start = GetTickCount64();
		if (m_kind == Kind::Convert) {
			try { m_lame = FindLame(m_settings.lamePath); } catch (std::exception const& e) { m_fatal = e.what(); return; }
			ConvertAll(status, abort);
			if (m_mode == Mode::Replace && !abort.is_aborting()) {
				for (auto& job : m_jobs) {
					if (job.status != Job::Status::Ok) continue;
					job.swap = static_cast<int>(m_swaps.size());
					Swap s;
					s.remove = job.src;
					s.keep = job.dest;
					s.removeBytes = job.srcBytes;
					s.keepBytes = job.destBytes;
					m_swaps.push_back(std::move(s));
				}
			}
		}
		if (abort.is_aborting() || m_swaps.empty()) return;
		if (m_settings.updateM3uFiles && !m_settings.mainFolder.is_empty()) {
			status.set_item("Updating .m3u/.m3u8 files...");
			UpdateM3uFiles(Wide(m_settings.mainFolder), m_swaps, m_settings.keepBackup, m_m3uLog, abort);
		}
	}

	void on_done(ctx_t wnd, bool aborted) override {
		if (!m_fatal.is_empty()) { popup_message::g_complain("FLAC to MP3", m_fatal); return; }
		auto db = metadb::get();
		metadb_handle_list refresh;   // files whose info foobar2000 should (re)read

		// Test mode: put each new MP3 after its FLAC.
		std::map<std::wstring, AddedMp3> mp3For;   // PathKey(FLAC) -> MP3
		for (auto& job : m_jobs) {
			if (job.status != Job::Status::Ok) continue;
			metadb_handle_ptr mp3;
			db->handle_create_replace_path(mp3, job.handle, PFC_string_formatter() << "file://" << Utf8(job.dest).c_str());
			refresh.add_item(mp3);
			mp3For[PathKey(job.src)] = { PathKey(job.dest), mp3 };
			if (job.swap >= 0) m_swaps[job.swap].keepHandle = mp3;
		}
		if (m_kind == Kind::Convert && m_mode == Mode::Test && m_settings.addMp3AfterFlac && !mp3For.empty())
			AddAfterFlac(mp3For, m_playlistLog);

		m_settled = !aborted && !m_swaps.empty();
		if (m_settled) {
			const bool keepFlac = m_kind == Kind::KeepFlac;
			if (m_settings.updateFoobarPlaylists) SwapInPlaylists(m_swaps, keepFlac ? "FLAC" : "MP3", m_playlistLog);

			// Deletion goes last, once every playlist points at the kept files.
			if (keepFlac) {
				for (auto& s : m_swaps) s.removed = DeleteFileW(s.remove.c_str()) || !Exists(s.remove);
			} else {
				std::vector<std::wstring> paths;
				for (auto& s : m_swaps) paths.push_back(s.remove);
				const std::vector<bool> gone = RecycleFiles(paths);
				for (size_t i = 0; i < m_swaps.size(); ++i) m_swaps[i].removed = gone[i];
			}
			if (m_kind != Kind::Convert) for (auto& s : m_swaps) refresh.add_item(s.keepHandle);
		}

		if (refresh.get_count() > 0)
			metadb_io_v2::get()->load_info_async(refresh, metadb_io::load_info_force, wnd, metadb_io_v2::op_flag_background | metadb_io_v2::op_flag_delay_ui, nullptr);

		bool failed = false;
		const pfc::string8 report = Report(aborted, failed);
		Trace(PFC_string_formatter() << "REPORT\n" << report);
		FB2K_console_formatter() << "FLAC to MP3:\n" << report;
		popup_message::g_show(report, "FLAC to MP3", failed ? popup_message::icon_error : popup_message::icon_information);
	}

private:
	void ConvertAll(threaded_process_status& status, abort_callback& abort) {
		const size_t count = m_jobs.size();
		unsigned threads = m_settings.threads ? m_settings.threads : (std::max)(1u, std::thread::hardware_concurrency());
		threads = static_cast<unsigned>(std::min<size_t>(threads, count));

		std::atomic<size_t> next{ 0 }, done{ 0 };
		std::vector<std::thread> pool;
		for (unsigned t = 0; t < threads; ++t) {
			pool.emplace_back([&] {
				for (;;) {
					const size_t i = next++;
					if (i >= count) return;
					Job& job = m_jobs[i];
					if (abort.is_aborting()) { job.status = Job::Status::Cancelled; ++done; continue; }
					{ std::lock_guard<std::mutex> lock(m_mutex); m_current = Utf8(job.src); }
					try { ConvertOne(job, m_settings, m_lame, m_quality, abort); }
					catch (exception_aborted const&) { job.status = Job::Status::Cancelled; }
					catch (std::exception const& e) { job.status = Job::Status::Failed; job.message = e.what(); }
					catch (...) { job.status = Job::Status::Failed; job.message = "unknown error"; }
					++done;
				}
			});
		}
		while (done < count) {
			status.set_progress(done, count);
			{ std::lock_guard<std::mutex> lock(m_mutex); status.set_item_path(m_current); }
			Sleep(150);
		}
		for (auto& t : pool) t.join();
		status.set_progress(count, count);
	}

	pfc::string8 Report(bool aborted, bool& failedOut) const {
		const pfc::string8 elapsed = FormatElapsed(GetTickCount64() - m_start);
		pfc::string_formatter r, tracks;
		std::vector<std::wstring> paths;
		std::wstring base;   // common folder of the listed tracks

		// Totals over the removed files of settled pairs.
		size_t removedCount = 0, notRemoved = 0;
		uint64_t removedBytes = 0, keptBytes = 0;
		for (auto& s : m_swaps) {
			if (!m_settled) continue;
			if (s.removed) { ++removedCount; removedBytes += s.removeBytes; keptBytes += s.keepBytes; }
			else ++notRemoved;
		}

		if (m_kind == Kind::Convert) {
			size_t ok = 0, skipped = 0, failed = 0, cancelled = 0;
			uint64_t flacBytes = 0, mp3Bytes = 0;
			for (auto& job : m_jobs) paths.push_back(job.src);
			base = CommonFolder(paths);
			for (auto& job : m_jobs) {
				const pfc::string8 name = RelativeTo(job.src, base);
				switch (job.status) {
				case Job::Status::Ok: {
					++ok;
					flacBytes += job.srcBytes;
					mp3Bytes += job.destBytes;
					tracks << "  OK    " << name << "   " << FormatSize(job.srcBytes) << " -> " << FormatSize(job.destBytes) << ", " << FormatChange(job.srcBytes, job.destBytes);
					if (job.seconds > 0) tracks << ", " << static_cast<unsigned>(job.audioBytes * 8 / job.seconds / 1000 + 0.5) << " kbps";
					tracks << "\n";
					if (job.swap >= 0 && m_settled && !m_swaps[job.swap].removed)
						tracks << "  WARN  " << name << ": converted and switched in playlists, but the FLAC could not be moved to the Recycle Bin (in use?)\n";
					break;
				}
				case Job::Status::Skipped: ++skipped; tracks << "  SKIP  " << name << ": " << job.message << "\n"; break;
				case Job::Status::Failed: ++failed; tracks << "  FAIL  " << name << ": " << job.message << "\n"; break;
				default: ++cancelled; tracks << "  STOP  " << name << ": cancelled\n"; break;
				}
			}
			failedOut = failed > 0;

			r << (m_mode == Mode::Replace ? "Replace FLAC with " : "Convert to MP3, ") << QualityName(m_quality)
				<< (m_mode == Mode::Test ? " (test, FLAC kept)" : "") << "\n";
			r << ok << " converted, " << skipped << " skipped, " << failed << " failed";
			if (cancelled) r << ", " << cancelled << " cancelled";
			r << " in " << elapsed << "\n\n";

			if (ok) {
				r << "Size:  FLAC " << FormatSize(flacBytes) << " -> MP3 " << FormatSize(mp3Bytes) << " (" << FormatChange(flacBytes, mp3Bytes) << ")\n";
				if (m_mode == Mode::Test) {
					r << "Disk:  FLACs kept, so the MP3s use " << FormatSize(mp3Bytes) << " extra for now.";
					if (mp3Bytes < flacBytes) r << " Keeping the MP3s would save " << FormatSize(flacBytes - mp3Bytes) << ".";
					r << "\nNext:  select the tracks, then Convert to MP3 > Keep MP3, remove FLAC  or  Keep FLAC, remove MP3.\n";
				} else if (aborted) {
					r << "Cancelled, so nothing was replaced or deleted. The MP3s written so far sit next to their FLAC:\n"
						"       settle them with Convert to MP3 > Keep MP3 or Keep FLAC.\n";
				} else {
					SavedLine(r, removedCount, removedBytes, keptBytes);
				}
			}
		} else {
			const bool keepMp3 = m_kind == Kind::KeepMp3;
			for (auto& s : m_swaps) paths.push_back(s.remove);
			base = CommonFolder(paths);
			for (auto& s : m_swaps) {
				const pfc::string8 name = RelativeTo(s.remove, base);
				if (!m_settled) tracks << "  STOP  " << name << ": cancelled\n";
				else if (s.removed) tracks << "  OK    " << name << "   " << FormatSize(s.removeBytes) << (keepMp3 ? " to the Recycle Bin, MP3 kept (" : " deleted, FLAC kept (") << FormatSize(s.keepBytes) << ")\n";
				else tracks << "  FAIL  " << name << ": switched in playlists, but could not be " << (keepMp3 ? "moved to the Recycle Bin" : "deleted") << " (in use?)\n";
			}
			failedOut = notRemoved > 0;

			r << (keepMp3 ? "Keep MP3, remove FLAC" : "Keep FLAC, remove MP3") << "\n";
			r << removedCount << " done, " << m_skipped << " skipped";
			if (notRemoved) r << ", " << notRemoved << " failed";
			if (aborted) r << " (cancelled, nothing deleted)";
			r << " in " << elapsed << "\n\n";
			if (keepMp3) SavedLine(r, removedCount, removedBytes, keptBytes);
			else if (removedCount) r << "Freed " << FormatSize(removedBytes) << ": " << removedCount << " MP3 deleted permanently.\n";
		}

		// Playlists.
		const bool settling = !m_swaps.empty() && m_settled;
		if (!m_playlistLog.empty() || !m_m3uLog.empty() || settling) {
			r << "\nPlaylists:\n";
			for (auto& line : m_playlistLog) r << line << "\n";
			for (auto& line : m_m3uLog) r << line << "\n";
			if (settling) {
				if (m_playlistLog.empty() && m_m3uLog.empty()) r << "  no playlist entries pointed at these files\n";
				if (!m_settings.updateFoobarPlaylists) r << "  foobar2000 playlists: not updated (off in Preferences)\n";
				if (!m_settings.updateM3uFiles || m_settings.mainFolder.is_empty()) r << "  .m3u/.m3u8 files: not updated (off, or no main folder in Preferences)\n";
			}
		}

		r << "\nTracks" << (base.empty() ? "" : " in ") << (base.empty() ? pfc::string8() : Utf8(base)) << ":\n" << tracks;
		for (auto& line : m_notes) r << "  " << line << "\n";
		if (!m_lame.empty()) r << "\nlame.exe: " << Utf8(m_lame).c_str() << "\n";
		return r;
	}

	// "Saved 314 MB: 12 FLAC (412 MB) moved to the Recycle Bin, ..."
	static void SavedLine(pfc::string_formatter& r, size_t count, uint64_t flacBytes, uint64_t mp3Bytes) {
		if (count == 0) return;
		if (flacBytes >= mp3Bytes) r << "Saved " << FormatSize(flacBytes - mp3Bytes) << ": ";
		r << count << " FLAC (" << FormatSize(flacBytes) << ") moved to the Recycle Bin, replaced by " << FormatSize(mp3Bytes) << " of MP3.\n"
			<< "       The space is freed when the Recycle Bin is emptied.\n";
	}

	const Kind m_kind;
	const Settings m_settings;
	Quality m_quality = Quality::V0;
	Mode m_mode = Mode::Test;
	std::vector<Job> m_jobs;
	std::vector<Swap> m_swaps;
	size_t m_skipped = 0;
	std::vector<pfc::string8> m_notes;         // selection items that were not processed
	std::vector<pfc::string8> m_m3uLog;        // written on the worker thread
	std::vector<pfc::string8> m_playlistLog;   // written on the main thread
	std::wstring m_lame;
	pfc::string8 m_fatal;
	uint64_t m_start = 0;
	bool m_settled = false;
	std::mutex m_mutex;
	pfc::string8 m_current;
};

// Native path of a local, single-track file, or empty.
std::wstring LocalPath(const metadb_handle_ptr& h) {
	pfc::string8 native;
	if (h->get_subsong_index() != 0 || !filesystem::g_get_native_path(h->get_path(), native)) return {};
	return Wide(native);
}

pfc::string8 PlaylistTargets(const Settings& s) {
	pfc::string_formatter out;
	if (s.updateFoobarPlaylists) out << "foobar2000 playlists";
	if (s.updateM3uFiles && !s.mainFolder.is_empty()) out << (out.is_empty() ? "" : " and ") << ".m3u/.m3u8 files under " << s.mainFolder;
	return out;
}

bool Confirm(const char* text) {
	return uMessageBox(core_api::get_main_window(), text, "FLAC to MP3", MB_OKCANCEL | MB_ICONQUESTION) == IDOK;
}

void Run(service_ptr_t<Task> task, const char* title) {
	threaded_process::g_run_modeless(task,
		threaded_process::flag_show_progress | threaded_process::flag_show_item | threaded_process::flag_show_abort,
		core_api::get_main_window(), title);
}

} // namespace

const char* QualityName(Quality q) {
	switch (q) {
	case Quality::CBR320: return "CBR 320 kbps";
	case Quality::V0: return "VBR V0";
	case Quality::V1: return "VBR V1";
	default: return "VBR V2";
	}
}

void RunConversion(metadb_handle_list_cref items, Quality quality, Mode mode) {
	Trace(PFC_string_formatter() << "RunConversion: " << items.get_count() << " item(s), mode " << static_cast<int>(mode));
	const Settings settings = LoadSettings();
	std::vector<Job> jobs;
	std::vector<pfc::string8> notes;
	std::set<std::wstring> seen;
	size_t notFlac = 0;

	for (size_t i = 0; i < items.get_count(); ++i) {
		const metadb_handle_ptr& h = items[i];
		if (h->get_subsong_index() != 0) {
			notes.push_back(PFC_string_formatter() << "SKIP  " << h->get_path() << ": multi-track FLAC (cue sheet) is not supported");
			continue;
		}
		const std::wstring path = LocalPath(h);
		if (!EndsWithI(path, L".flac")) { ++notFlac; continue; }
		if (!seen.insert(PathKey(path)).second) continue;
		Job job;
		job.handle = h;
		job.src = path;
		job.dest = path.substr(0, path.size() - 5) + L".mp3";
		jobs.push_back(std::move(job));
	}
	if (notFlac) notes.push_back(PFC_string_formatter() << "SKIP  " << notFlac << " selected item(s) are not local .flac files");

	if (jobs.empty()) {
		pfc::string_formatter msg;
		msg << "No local FLAC files in the selection.\n";
		for (auto& line : notes) msg << "\n" << line;
		popup_message::g_show(msg, "FLAC to MP3");
		return;
	}

	if (mode == Mode::Replace && settings.confirmDelete) {
		uint64_t bytes = 0;
		for (auto& job : jobs) bytes += FileSize(job.src);
		pfc::string_formatter msg;
		msg << jobs.size() << " FLAC file(s) (" << FormatSize(bytes) << ") will be converted to MP3 " << QualityName(quality) << ".\n\n"
			<< "When all of them are done, each converted FLAC is replaced with its MP3";
		const pfc::string8 targets = PlaylistTargets(settings);
		if (!targets.is_empty()) msg << " in " << targets;
		msg << ", and then moved to the Recycle Bin. Cancelling the conversion replaces nothing.\n\nContinue?";
		if (!Confirm(msg)) return;
	}

	Run(Task::Convert(std::move(jobs), quality, mode, settings, std::move(notes)),
		mode == Mode::Replace ? "Replacing FLAC with MP3" : "Converting FLAC to MP3");
}

void RunKeep(metadb_handle_list_cref items, Keep keep) {
	const Settings settings = LoadSettings();
	auto db = metadb::get();
	std::vector<Swap> swaps;
	std::vector<pfc::string8> notes;
	std::set<std::wstring> seen;
	size_t skipped = 0, other = 0;

	// Either file of a pair may be selected; the other one is the same name with the other extension.
	for (size_t i = 0; i < items.get_count(); ++i) {
		const std::wstring path = LocalPath(items[i]);
		const bool isFlac = EndsWithI(path, L".flac"), isMp3 = EndsWithI(path, L".mp3");
		if (!isFlac && !isMp3) { ++other; continue; }
		const std::wstring stem = path.substr(0, path.size() - (isFlac ? 5 : 4));
		const std::wstring flac = stem + L".flac", mp3 = stem + L".mp3";
		if (!seen.insert(PathKey(flac)).second) continue;
		if (!Exists(flac) || !Exists(mp3)) {
			++skipped;
			notes.push_back(PFC_string_formatter() << "SKIP  " << Utf8(path).c_str() << ": no " << (isFlac ? "MP3" : "FLAC") << " next to it");
			continue;
		}
		Swap s;
		s.remove = keep == Keep::Mp3 ? flac : mp3;
		s.keep = keep == Keep::Mp3 ? mp3 : flac;
		db->handle_create_replace_path(s.keepHandle, items[i], PFC_string_formatter() << "file://" << Utf8(s.keep).c_str());
		s.removeBytes = FileSize(s.remove);
		s.keepBytes = FileSize(s.keep);
		swaps.push_back(std::move(s));
	}
	if (other) notes.push_back(PFC_string_formatter() << "SKIP  " << other << " selected item(s) are not local .flac/.mp3 files");

	if (swaps.empty()) {
		pfc::string_formatter msg;
		msg << "No FLAC with an MP3 next to it in the selection.\n";
		for (auto& line : notes) msg << "\n" << line;
		popup_message::g_show(msg, "FLAC to MP3");
		return;
	}

	if (settings.confirmDelete) {
		uint64_t bytes = 0;
		for (auto& s : swaps) bytes += s.removeBytes;
		const pfc::string8 targets = PlaylistTargets(settings);
		pfc::string_formatter msg;
		if (keep == Keep::Mp3) {
			msg << swaps.size() << " FLAC file(s) (" << FormatSize(bytes) << ") will be replaced with the MP3 next to them";
			if (!targets.is_empty()) msg << " in " << targets;
			msg << ", and then moved to the Recycle Bin.";
		} else {
			msg << swaps.size() << " MP3 file(s) (" << FormatSize(bytes) << ") will be DELETED PERMANENTLY (not to the Recycle Bin)";
			if (!targets.is_empty()) msg << " after " << targets << " are pointed back at the FLAC";
			msg << ".";
		}
		if (skipped) msg << "\n\n" << skipped << " selected item(s) have no counterpart and are skipped.";
		msg << "\n\nContinue?";
		if (!Confirm(msg)) return;
	}

	Run(Task::Settle(keep, std::move(swaps), skipped, settings, std::move(notes)),
		keep == Keep::Mp3 ? "Keeping MP3, removing FLAC" : "Keeping FLAC, removing MP3");
}

} // namespace flac2mp3
