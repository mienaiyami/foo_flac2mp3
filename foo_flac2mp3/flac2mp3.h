#pragma once

namespace flac2mp3 {
	enum class Quality { CBR320, V0, V1, V2 };

	// What a conversion does with the source FLAC.
	enum class Mode {
		Test,      // FLAC kept: the MP3 is written next to it for comparison
		Replace,   // after all tracks are converted, playlists switch to the MP3 and the FLAC goes to the Recycle Bin
	};

	// Which file of an existing FLAC/MP3 pair survives when a test is settled.
	enum class Keep {
		Mp3,    // FLAC goes to the Recycle Bin
		Flac,   // MP3 is deleted permanently
	};

	// Snapshot of Preferences > Tools > FLAC to MP3, taken on the main thread when a command starts.
	struct Settings {
		bool overwrite = true;
		bool addMp3AfterFlac = true;        // test mode: insert the MP3 after its FLAC in foobar2000 playlists
		bool confirmDelete = true;          // ask before any command that deletes files
		bool updateFoobarPlaylists = true;  // replace/keep: switch entries in foobar2000 playlists
		bool updateM3uFiles = true;         // replace/keep: switch entries in .m3u/.m3u8 files under mainFolder
		bool keepBackup = false;            // write <playlist>.bak before changing a .m3u/.m3u8
		pfc::string8 mainFolder;            // root scanned for .m3u/.m3u8; empty disables the rewrite
		pfc::string8 lamePath;              // empty = search PATH, then <foobar2000>\encoders
		unsigned threads = 0;               // 0 = one per CPU core
	};

	Settings LoadSettings();

	// Appends to %TEMP%\foo_flac2mp3_trace.log in test builds (FLAC2MP3_TEST); no-op otherwise.
#ifdef FLAC2MP3_TEST
	void Trace(const char* msg);
#else
	inline void Trace(const char*) {}
#endif
	const char* QualityName(Quality quality);
	void RunConversion(metadb_handle_list_cref items, Quality quality, Mode mode);
	void RunKeep(metadb_handle_list_cref items, Keep keep);
	void ShowSettings();
}
