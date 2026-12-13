#include "stdafx.h"
#include "flac2mp3.h"

DECLARE_COMPONENT_VERSION(
	"FLAC to MP3",
	"1.1.0",
	"Converts FLAC tracks to MP3 next to the source with lame.exe, copying all metadata and album art "
	"with foobar2000's own tag writer.\n\n"
	"Convert to MP3 > <quality>: test conversion, the FLAC is kept and the MP3 is added after it in playlists.\n"
	"Convert to MP3 > Replace FLAC with <quality>: converts, then switches playlists to the MP3 and moves the FLAC "
	"to the Recycle Bin.\n"
	"Convert to MP3 > Keep MP3 / Keep FLAC: settles a test without converting again.\n\n"
	"Settings: Preferences > Tools > FLAC to MP3."
);

VALIDATE_COMPONENT_FILENAME("foo_flac2mp3.dll");

FOOBAR2000_IMPLEMENT_CFG_VAR_DOWNGRADE;

namespace {
	using flac2mp3::Quality;

	// ---- Context menu layout ----
	// Convert to MP3 >
	//   CBR 320 kbps / VBR V0 / VBR V1 / VBR V2      (test: FLAC kept)
	//   ---
	//   Replace FLAC with CBR 320 kbps / ...         (FLAC replaced)
	//   ---
	//   Keep MP3, remove FLAC / Keep FLAC, remove MP3
	//   ---
	//   Settings...
	// Non-popup groups under the popup are drawn with separators between them.
	constexpr GUID guid_group = { 0x531fc76b, 0x23c5, 0x4649, { 0x99, 0xfe, 0x59, 0x88, 0x5e, 0x9a, 0xdd, 0x32 } };
	constexpr GUID guid_secTest = { 0xca196e4c, 0x5794, 0x484b, { 0xa1, 0x48, 0x91, 0x94, 0x6f, 0x40, 0xe7, 0x5b } };
	constexpr GUID guid_secReplace = { 0x1fbf6c10, 0xbc4a, 0x4973, { 0x9b, 0x2e, 0x7c, 0xa2, 0xa3, 0xed, 0xc2, 0xd4 } };
	constexpr GUID guid_secKeep = { 0x433d3950, 0x8ea7, 0x4af2, { 0xaa, 0x82, 0x99, 0x03, 0xb7, 0xcf, 0xf2, 0xee } };
	constexpr GUID guid_secSettings = { 0x99cd1c13, 0x4199, 0x4e72, { 0xa1, 0xd0, 0xe0, 0x62, 0x17, 0x9d, 0x1a, 0x0b } };

	contextmenu_group_popup_factory g_group(guid_group, contextmenu_groups::root, "Convert to MP3", 0);
	contextmenu_group_factory g_secTest(guid_secTest, guid_group, 0);
	contextmenu_group_factory g_secReplace(guid_secReplace, guid_group, 1);
	contextmenu_group_factory g_secKeep(guid_secKeep, guid_group, 2);
	contextmenu_group_factory g_secSettings(guid_secSettings, guid_group, 3);

	enum class Action { Test, Replace, KeepMp3, KeepFlac, Settings };

	// guidId is the last byte of the item GUID. The test items and Settings keep the 1.0 ids, so keyboard
	// shortcuts bound to them survive the upgrade. Names must stay unique: /context_command matches bare names.
	struct Command {
		Action action;
		Quality quality;
		const char* name;
		unsigned char guidId;
		const char* description;
	};

	constexpr Command kTest[] = {
		{ Action::Test, Quality::CBR320, "CBR 320 kbps", 0x00, "Converts to MP3 CBR 320 kbps and keeps the FLAC, to compare them." },
		{ Action::Test, Quality::V0, "VBR V0", 0x01, "Converts to MP3 VBR V0 and keeps the FLAC, to compare them." },
		{ Action::Test, Quality::V1, "VBR V1", 0x02, "Converts to MP3 VBR V1 and keeps the FLAC, to compare them." },
		{ Action::Test, Quality::V2, "VBR V2", 0x03, "Converts to MP3 VBR V2 and keeps the FLAC, to compare them." },
	};
	constexpr Command kReplace[] = {
		{ Action::Replace, Quality::CBR320, "Replace FLAC with CBR 320 kbps", 0x10, "Converts to MP3 CBR 320 kbps, then replaces the FLAC with it in playlists and moves the FLAC to the Recycle Bin." },
		{ Action::Replace, Quality::V0, "Replace FLAC with VBR V0", 0x11, "Converts to MP3 VBR V0, then replaces the FLAC with it in playlists and moves the FLAC to the Recycle Bin." },
		{ Action::Replace, Quality::V1, "Replace FLAC with VBR V1", 0x12, "Converts to MP3 VBR V1, then replaces the FLAC with it in playlists and moves the FLAC to the Recycle Bin." },
		{ Action::Replace, Quality::V2, "Replace FLAC with VBR V2", 0x13, "Converts to MP3 VBR V2, then replaces the FLAC with it in playlists and moves the FLAC to the Recycle Bin." },
	};
	constexpr Command kKeep[] = {
		{ Action::KeepMp3, Quality::V0, "Keep MP3, remove FLAC", 0x20, "For tracks converted earlier: replaces the FLAC with the MP3 next to it in playlists and moves the FLAC to the Recycle Bin. Select either file." },
		{ Action::KeepFlac, Quality::V0, "Keep FLAC, remove MP3", 0x21, "For tracks converted earlier: points playlists back at the FLAC and deletes the MP3 next to it permanently. Select either file." },
	};
	constexpr Command kSettings[] = {
		{ Action::Settings, Quality::V0, "Settings...", 0x04, "Opens Preferences > Tools > FLAC to MP3." },
	};

	void Execute(const Command& cmd, metadb_handle_list_cref data) {
		flac2mp3::Trace(PFC_string_formatter() << "command " << cmd.name << ", " << data.get_count() << " item(s)");
		try {
			switch (cmd.action) {
			case Action::Test: flac2mp3::RunConversion(data, cmd.quality, flac2mp3::Mode::Test); break;
			case Action::Replace: flac2mp3::RunConversion(data, cmd.quality, flac2mp3::Mode::Replace); break;
			case Action::KeepMp3: flac2mp3::RunKeep(data, flac2mp3::Keep::Mp3); break;
			case Action::KeepFlac: flac2mp3::RunKeep(data, flac2mp3::Keep::Flac); break;
			case Action::Settings: flac2mp3::ShowSettings(); break;
			}
		} catch (std::exception const& e) {
			popup_message::g_complain("FLAC to MP3: could not start", e);
		}
	}

	// One menu section: a fixed list of commands under one group.
	template <const GUID* Parent, const Command* Commands, unsigned Count>
	class Section : public contextmenu_item_simple {
	public:
		GUID get_parent() override { return *Parent; }
		unsigned get_num_items() override { return Count; }
		void get_item_name(unsigned index, pfc::string_base& out) override { out = Commands[index].name; }
		void context_command(unsigned index, metadb_handle_list_cref data, const GUID&) override { Execute(Commands[index], data); }

		GUID get_item_guid(unsigned index) override {
			GUID g = { 0xa6d78ff6, 0x06ba, 0x496d, { 0xb6, 0xd1, 0x50, 0x06, 0xeb, 0xa8, 0xbd, 0x00 } };
			g.Data4[7] = Commands[index].guidId;
			return g;
		}

		bool get_item_description(unsigned index, pfc::string_base& out) override {
			out = Commands[index].description;
			return true;
		}
	};

	contextmenu_item_factory_t<Section<&guid_secTest, kTest, _countof(kTest)>> g_test;
	contextmenu_item_factory_t<Section<&guid_secReplace, kReplace, _countof(kReplace)>> g_replace;
	contextmenu_item_factory_t<Section<&guid_secKeep, kKeep, _countof(kKeep)>> g_keep;
	contextmenu_item_factory_t<Section<&guid_secSettings, kSettings, _countof(kSettings)>> g_settings;
}
