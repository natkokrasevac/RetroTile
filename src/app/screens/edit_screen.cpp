// ps5fwdgen - Create or edit one forwarder, laid out as the Aurora Shelf
// concept (ps5-homebrew-ui src/concepts/aurora.cpp): the forwarder is the
// hero (floating artwork, display title, meta line, a completeness bar) over
// its own background, with the form on a frosted details sheet below, and
// its selection music playing on a mixer deck.
// Copyright (C) 2026 heydemoura
// SPDX-License-Identifier: GPL-3.0-or-later

#include "app/keyboard_prompt.hpp"
#include "app/screens/edit_screen.hpp"

#include "app/context.hpp"
#include "app/preview_music.hpp"
#include "app/screens/app_picker_screen.hpp"
#include "app/screens/art_screen.hpp"
#include "app/screens/file_picker_screen.hpp"
#include "app/tile.hpp"
#include "audio/at9.hpp"
#include "core/json.hpp"
#include "core/tween.hpp"
#include "fwd/image.hpp"
#include "fwd/crux2_library.hpp"
#include "fwd/eden_library.hpp"
#include "fwd/ecam_library.hpp"
#include "fwd/porpoise_library.hpp"
#include "fwd/ps2_library.hpp"
#include "fwd/psswan_library.hpp"
#include "fwd/library_game.hpp"
#include "fwd/psx_library.hpp"
#include "fwd/retroarch_library.hpp"
#include "fwd/rom_library.hpp"
#include "fwd/rom_name.hpp"
#include "fwd/store.hpp"
#include "fwd/stream_catalog.hpp"
#include "fwd/x360_library.hpp"
#include "gfx/gl_batch.hpp"
#include "gfx/renderer.hpp"
#include "net/at9_convert.hpp"
#include "net/game_desc.hpp"
#include "net/steamgriddb.hpp"
#include "platform/app_paths.hpp"
#include "platform/ps5/system.hpp"
#include "ra/retroachievements.hpp"
#include "ui/components/dialog.hpp"
#include "ui/components/form.hpp"
#include "ui/components/input_prompt.hpp"
#include "ui/components/toast.hpp"
#include "ui/fonts.hpp"
#include "ui/motion.hpp"

#include <GL/glcorearb.h>

#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <memory>
#include <sys/stat.h>
#include <mutex>
#include <pthread.h>
#include <string>
#include <utility>
#include <vector>

namespace fwd
{

namespace
{

using hui::gfx::Color;
using hui::gfx::Rect;

extern "C" void glDeleteTextures(int n, const unsigned int *textures);

bool read_whole_file(const std::string &path, std::vector<unsigned char> &out)
{
    std::FILE *file = std::fopen(path.c_str(), "rb");
    if (file == nullptr)
        return false;
    out.clear();
    unsigned char buffer[65536];
    std::size_t got;
    while ((got = std::fread(buffer, 1, sizeof(buffer), file)) > 0)
        out.insert(out.end(), buffer, buffer + got);
    std::fclose(file);
    return !out.empty();
}

enum Row
{
    RowName = 1,
    RowTarget,
    RowTargetId,
    RowTitleId,
    RowRom,
    RowCore,
    RowPc,
    RowApp,
    RowExit,
    RowAutoArt,
    RowIcon,
    RowBadge,
    RowBackground,
    RowLogo,
    RowDescription,
    RowMusic,
    RowClearArt,
    RowTrophies,
    RowTrophiesId,
    RowTrophiesRemove,
    RowGenerate,
    RowDelete,
};

enum class DialogKind
{
    none,
    delete_forwarder,
    remove_trophies,
};

enum class Prompting
{
    none,
    name,
    target_id,
    title_id,
    pc,
    app,
    description,
    ra_game_id,
};

const Color kWhite = Color::rgb(0xffffff);
const Color kInk = Color::rgb(0x0b0d16);
constexpr float kMargin = 96.0f;
// The concept's details sheet, 120 in from both sides at the bottom of the
// screen; a little shorter than the concept's 500 so the app's hint bar
// below it stays visible.
constexpr float kSheetHeight = 676.0f;
constexpr Rect kSheet{96.0f, 308.0f, 1728.0f, kSheetHeight};
constexpr Rect kFormBounds{kSheet.x + 36.0f, kSheet.y + 24.0f, 892.0f, kSheetHeight - 48.0f};
constexpr float kTileW = 232.0f;
constexpr float kTileH = 112.0f;
constexpr float kTilePitch = 250.0f;

bool dir_exists(const std::string &path)
{
    struct stat st;
    return ::stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

bool target_installed(const std::string &forwarders_root, const char *title_id)
{
    if (title_id == nullptr || title_id[0] == '\0')
        return true;
    const std::string id(title_id);
    return dir_exists("/user/app/" + id) || dir_exists(forwarders_root + "/" + id) ||
           dir_exists("/data/homebrew/" + id);
}

std::string normalize_title_simple(const std::string &raw)
{
    std::string out;
    out.reserve(raw.size());
    bool in_paren = false;
    bool in_bracket = false;
    bool prev_space = true;
    for (unsigned char c : raw)
    {
        if (c == '(') { in_paren = true; continue; }
        if (c == ')') { in_paren = false; continue; }
        if (c == '[') { in_bracket = true; continue; }
        if (c == ']') { in_bracket = false; continue; }
        if (in_paren || in_bracket)
            continue;
        if (std::isalnum(c) != 0)
        {
            out.push_back(static_cast<char>(std::tolower(c)));
            prev_space = false;
        }
        else if (!prev_space)
        {
            out.push_back(' ');
            prev_space = true;
        }
    }
    while (!out.empty() && out.back() == ' ')
        out.pop_back();
    return out;
}

class EditScreen final : public Screen
{
  public:
    EditScreen(Context &context, Forwarder initial, bool editing)
        : context_(&context), forwarder_(std::move(initial)), editing_(editing)
    {
        if (editing_ && !forwarder_.title_id.empty())
        {
            Forwarder fresh;
            if (load_forwarder(context.settings.forwarders_root + "/" + forwarder_.title_id, fresh))
                forwarder_ = std::move(fresh);
        }
        for (const Target &t : known_targets())
        {
            const bool is_generic = t.title_id[0] == '\0';
            const bool is_current = editing_ && !is_generic && forwarder_.target == t.title_id;
            if (is_generic || is_current ||
                target_installed(context.settings.forwarders_root, t.title_id))
                targets_.push_back(t);
        }
        if (!editing_ && forwarder_.title_id.empty())
            forwarder_.title_id = new_title_id(context.settings.forwarders_root);
        if (forwarder_.target.empty() && !targets_.empty() && targets_.front().title_id[0] != '\0')
            forwarder_.target = targets_.front().title_id;
        target_index_ = index_for_target(forwarder_.target);
        sync_stream();
        restyle(context);
        form_.set_bounds(kFormBounds);
        form_.set_active(true);
        if (!editing_)
        {
            wizard_step_ = 1;
            existing_tiles_ = scan_forwarders(context.settings.forwarders_root);
            load_installed_trophy_titles();
            refresh_wizard_games(context);
        }
        build(context);
        bind_keyboard_prompt(prompt_); // R2 confirms
        prompt_.style.buttons = false; // single Done: the keyboard's own key (closes on press)
    }

    ~EditScreen() override
    {
        join_convert();
        join_delete();
        join_ra_sync();
        join_autofill();
        if (context_->music != nullptr)
            context_->music->stop();
        release_textures();
    }

    void restyle(Context &context) override
    {
        form_.style.theme = context.theme;
        form_.style.panel = false; // the frosted sheet is the panel
        form_.style.on_page = true;
        form_.style.dividers = false;
        dialog_.style.theme = context.theme;
        toasts_.style.theme = context.theme;
        style_keyboard_prompt(prompt_, context.theme);
    }

    int index_for_target(const std::string &id) const
    {
        for (std::size_t i = 0; i < targets_.size(); ++i)
        {
            if (id == targets_[i].title_id && targets_[i].title_id[0] != '\0')
                return static_cast<int>(i);
        }
        return static_cast<int>(targets_.size()) - 1; // Generic
    }

    bool target_is_generic() const
    {
        return target_index_ == static_cast<int>(targets_.size()) - 1;
    }

    const Target &current_target() const
    {
        return targets_[static_cast<std::size_t>(target_index_)];
    }

    // Reads what the streaming client published and lines the PC choice up with
    // the PC this forwarder names. A new forwarder takes the first PC.
    void sync_stream()
    {
        catalog_.clear();
        pc_index_ = 0;
        pc_custom_ = false;
        if (!is_stream_target(forwarder_.target))
            return;
        catalog_ = read_stream_catalog();
        if (catalog_.empty())
            return;
        const int found = find_stream_pc(catalog_, forwarder_.pc);
        if (found >= 0)
            pc_index_ = found;
        else if (forwarder_.pc.empty() && !editing_)
            forwarder_.pc = stream_pc_argument(catalog_, catalog_[0]);
        else
        {
            // Typed earlier, or left to the last PC used: kept as one more choice.
            pc_custom_ = true;
            pc_custom_value_ = forwarder_.pc;
            pc_index_ = static_cast<int>(catalog_.size());
        }
    }

    // The PC chosen from the published list; nullptr when it is not one of them.
    const StreamPc *selected_pc() const
    {
        return pc_index_ >= 0 && pc_index_ < static_cast<int>(catalog_.size())
                   ? &catalog_[static_cast<std::size_t>(pc_index_)]
                   : nullptr;
    }

    std::vector<std::string> pc_options() const
    {
        std::vector<std::string> options;
        for (const StreamPc &pc : catalog_)
            options.push_back(stream_pc_argument(catalog_, pc) == pc.name
                                  ? pc.name
                                  : pc.name + " (" + pc.address + ")");
        if (pc_custom_)
            options.push_back(pc_custom_value_.empty() ? "The last one used" : pc_custom_value_);
        return options;
    }

    // The app picked from the list: its name, and its box art as the tile icon
    // unless the player chose an icon of their own.
    void pick_app(const StreamApp &app)
    {
        forwarder_.app = app.name;
        if (forwarder_.display_name.empty())
            forwarder_.display_name = app.name;
        if (!app.poster.empty() && (!has_icon() || icon_from_poster_))
        {
            const std::vector<unsigned char> art = read_stream_file(app.poster);
            std::vector<unsigned char> icon =
                art.empty() ? art : make_poster_icon_png(art.data(), art.size());
            if (!icon.empty())
            {
                assets_.icon_png = std::move(icon);
                icon_dirty_ = true;
                icon_from_poster_ = true;
            }
        }
        dirty_ = true;
        build(*context_);
    }

    // The game picked from the emulator's library: its path, its name, and its
    // cover as the tile icon unless the player chose an icon of their own.
    void pick_game(const LibraryGame &game)
    {
        forwarder_.rom = game.path;
        if (forwarder_.display_name.empty())
            forwarder_.display_name = game.name;
        if (!has_icon() || icon_from_poster_)
        {
            const std::vector<unsigned char> art = game_art(game);
            std::vector<unsigned char> icon =
                art.empty() ? art : make_poster_icon_png(art.data(), art.size());
            if (!icon.empty())
            {
                assets_.icon_png = std::move(icon);
                icon_dirty_ = true;
                icon_from_poster_ = true;
            }
        }
        dirty_ = true;
        build(*context_);
    }

    static std::vector<unsigned char> game_art(const LibraryGame &game)
    {
        if (!game.cover.empty())
            return read_stream_file(game.cover);
        return game.kind == "GOD/STFS" ? x360_package_thumbnail(game.location)
                                       : std::vector<unsigned char>();
    }

    std::string selected_retroarch_core() const
    {
        for (const Argument &arg : forwarder_.extra_args)
            if (arg.key == "--core" && !arg.value.empty())
                return arg.value;
        return {};
    }

    void set_retroarch_core(const std::string &core_path)
    {
        auto &args = forwarder_.extra_args;
        args.erase(std::remove_if(args.begin(), args.end(),
                                  [](const Argument &a) { return a.key == "--core"; }),
                   args.end());
        if (!core_path.empty())
            args.push_back({"--core", core_path});
        dirty_ = true;
    }

    static bool core_matches_rom(const RetroArchCore &core, const std::string &rom_ext)
    {
        if (rom_ext.empty() || core.extensions.empty())
            return false;
        std::size_t start = 0;
        while (start <= core.extensions.size())
        {
            const std::size_t bar = core.extensions.find('|', start);
            const std::string_view token =
                bar == std::string::npos
                    ? std::string_view(core.extensions).substr(start)
                    : std::string_view(core.extensions).substr(start, bar - start);
            if (token == rom_ext)
                return true;
            if (bar == std::string::npos)
                break;
            start = bar + 1;
        }
        return false;
    }

    void open_core_list(Context &context)
    {
        cores_ = read_retroarch_cores();
        std::string rom_ext;
        const std::size_t dot = forwarder_.rom.find_last_of('.');
        const std::size_t slash = forwarder_.rom.find_last_of('/');
        if (dot != std::string::npos && (slash == std::string::npos || dot > slash))
        {
            rom_ext = forwarder_.rom.substr(dot + 1);
            for (char &c : rom_ext)
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        if (!rom_ext.empty())
        {
            std::stable_sort(cores_.begin(), cores_.end(),
                             [&](const RetroArchCore &a, const RetroArchCore &b)
                             {
                                 return core_matches_rom(a, rom_ext) &&
                                        !core_matches_rom(b, rom_ext);
                             });
        }

        PickList list;
        list.heading = "Pick a RetroArch core";
        list.caption = std::to_string(cores_.size()) +
                       (cores_.size() == 1 ? " core" : " cores") + " installed in RetroArch";
        list.no_art = "";
        {
            PickItem auto_item;
            auto_item.title = "Auto (let RetroArch detect)";
            auto_item.subtitle = "Uses RetroArch's playlist or unique extension match";
            list.items.push_back(std::move(auto_item));
        }
        for (const RetroArchCore &core : cores_)
        {
            PickItem item;
            item.title = core.name;
            if (!rom_ext.empty() && core_matches_rom(core, rom_ext))
                item.value = "Matches ." + rom_ext;
            item.subtitle = core.extensions;
            list.items.push_back(std::move(item));
        }

        EditScreen *self = this;
        context.push(make_list_picker_screen(
            context, std::move(list),
            [self](int index)
            {
                if (index == 0)
                    self->set_retroarch_core({});
                else if (index > 0 && static_cast<std::size_t>(index - 1) < self->cores_.size())
                    self->set_retroarch_core(self->cores_[static_cast<std::size_t>(index - 1)].path);
            }));
    }

    // The emulator's games, where it looks for them (fwd/x360_library.hpp,
    // fwd/psx_library.hpp).
    void open_game_list(Context &context)
    {
        const bool x360 = current_target().library == GameLibrary::x360;
        const bool eden = current_target().library == GameLibrary::eden;
        const bool ecam = current_target().library == GameLibrary::ecam;
        const bool ps2 = current_target().library == GameLibrary::ps2;
        const bool psswan = current_target().library == GameLibrary::psswan;
        const bool porpoise = current_target().library == GameLibrary::porpoise;
        const bool crux2 = current_target().library == GameLibrary::crux2;
        const bool retroarch = current_target().library == GameLibrary::retroarch;
        if (x360)
        {
            x360_install_ = find_x360_install(context.settings.forwarders_root, forwarder_.target);
            games_ = read_x360_library(x360_install_, x360_game_paths(x360_install_));
        }
        else if (eden)
            games_ = read_eden_library();
        else if (ecam)
            games_ = read_ecam_library();
        else if (ps2)
            games_ = read_ps2_library();
        else if (psswan)
            games_ = read_psswan_library();
        else if (porpoise)
            games_ = read_porpoise_library();
        else if (crux2)
            games_ = read_crux2_library();
        else if (retroarch)
            games_ = read_retroarch_library();
        else if (is_generic_rom_library(current_target().library))
            games_ = read_rom_library(current_target().library);
        else
            games_ = read_psx_library(psx_game_paths(), std::string(kPsxDataRoot) + "/covers");
        PickList list;
        list.heading = "Pick a game";
        list.caption = std::to_string(games_.size()) + (games_.size() == 1 ? " game" : " games") +
                       " where " + target_display_name(forwarder_.target) + " looks for them";
        if (x360 && x360_install_.empty())
            list.caption += " (not found in " + context.settings.forwarders_root + ")";
        list.fallback_title = eden ? "Choose a ROM file" : "Choose a file or folder";
        list.fallback_caption = eden ? "Browse for a ROM outside this list"
                                     : "For a game in a folder added in the emulator's settings";
        list.no_art = "no cover";
        for (const LibraryGame &game : games_)
        {
            PickItem item;
            item.title = game.name;
            item.value = game.kind;
            if (eden)
                item.subtitle = game.path;
            item.art = [game]() { return game_art(game); };
            list.items.push_back(std::move(item));
        }
        EditScreen *self = this;
        context.push(make_list_picker_screen(
            context, std::move(list),
            [self](int index)
            {
                if (index >= 0)
                    self->pick_game(self->games_[static_cast<std::size_t>(index)]);
                else
                    self->choose_game_file_ = true;
            }));
    }

    // A game file, or for PS5X360 a folder with its .xex, given by full path
    // (as PS5X360 sees it).
    void open_game_file(Context &context)
    {
        EditScreen *self = this;
        if (current_target().library == GameLibrary::eden)
        {
            const std::string files = eden_game_files();
            const std::string roms = files + (files == "/" ? "roms" : "/roms");
            context.push(make_file_picker_screen(context, roms, {".nsp", ".xci", ".nsz", ".xcz"},
                                                 [self](const std::string &path)
                                                 { self->pick_game(eden_game_from_file(path)); }));
            return;
        }
        if (current_target().library == GameLibrary::ps2 ||
            current_target().library == GameLibrary::crux2)
        {
            context.push(make_file_picker_screen(
                context, "/mnt/usb0", {".chd", ".iso", ".bin", ".cso", ".zso", ".gz", ".elf"},
                [self](const std::string &path)
                {
                    self->forwarder_.rom = path;
                    if (self->forwarder_.display_name.empty())
                        self->forwarder_.display_name =
                            library_game_name(self->forwarder_.target, path);
                    self->dirty_ = true;
                }));
            return;
        }
        if (current_target().library == GameLibrary::retroarch)
        {
            context.push(make_file_picker_screen(
                context, "/mnt/usb0", {},
                [self](const std::string &path)
                {
                    self->forwarder_.rom = path;
                    if (self->forwarder_.display_name.empty())
                        self->forwarder_.display_name =
                            library_game_name(self->forwarder_.target, path);
                    self->dirty_ = true;
                }));
            return;
        }
        if (current_target().library == GameLibrary::porpoise)
        {
            context.push(make_file_picker_screen(
                context, "/mnt/usb0",
                {".rvz", ".wbfs", ".gcz", ".wia", ".gcm", ".ciso", ".iso", ".dol", ".elf", ".m3u"},
                [self](const std::string &path)
                {
                    self->forwarder_.rom = path;
                    if (self->forwarder_.display_name.empty())
                        self->forwarder_.display_name =
                            library_game_name(self->forwarder_.target, path);
                    self->dirty_ = true;
                }));
            return;
        }
        if (current_target().library == GameLibrary::ecam)
        {
            context.push(make_file_picker_screen(
                context, "/mnt/usb0",
                {".nsp", ".xci", ".nsz", ".xcz", ".wua", ".wux", ".wud", ".rpx", ".3ds", ".cci",
                 ".cxi", ".cia", ".nds"},
                [self](const std::string &path)
                {
                    self->forwarder_.rom = path;
                    if (self->forwarder_.display_name.empty())
                        self->forwarder_.display_name =
                            library_game_name(self->forwarder_.target, path);
                    self->dirty_ = true;
                }));
            return;
        }
        if (is_generic_rom_library(current_target().library))
        {
            context.push(make_file_picker_screen(
                context, "/mnt/usb0", rom_library_extensions(current_target().library),
                [self](const std::string &path)
                {
                    self->forwarder_.rom = path;
                    if (self->forwarder_.display_name.empty())
                        self->forwarder_.display_name =
                            library_game_name(self->forwarder_.target, path);
                    self->dirty_ = true;
                }));
            return;
        }
        if (current_target().library == GameLibrary::psswan)
        {
            context.push(make_file_picker_screen(
                context, "/mnt/usb0", {".m3u", ".pbp", ".chd", ".cue", ".ccd", ".iso", ".img", ".bin"},
                [self](const std::string &path)
                {
                    self->forwarder_.rom = path;
                    if (self->forwarder_.display_name.empty())
                        self->forwarder_.display_name =
                            library_game_name(self->forwarder_.target, path);
                    self->dirty_ = true;
                }));
            return;
        }
        if (current_target().library == GameLibrary::psx)
        {
            context.push(make_file_picker_screen(context, std::string(kPsxDataRoot) + "/games", {},
                                                 [self](const std::string &path)
                                                 {
                                                     self->forwarder_.rom = path;
                                                     if (self->forwarder_.display_name.empty())
                                                         self->forwarder_.display_name =
                                                             library_game_name(
                                                                 self->forwarder_.target, path);
                                                     self->dirty_ = true;
                                                 }));
            return;
        }
        context.push(make_file_picker_screen(
            context, "/data", {},
            [self](const std::string &path)
            {
                std::string file = path;
                if (!path.empty() && path.back() == '/') // a game kept as a folder
                {
                    file = x360_folder_executable(path);
                    if (file.empty())
                    {
                        self->toasts_.push(hui::ui::StatusKind::warning, "No game in that folder",
                                           "It needs default.xex, or a single .xex.");
                        return;
                    }
                }
                self->forwarder_.rom = x360_path_for(self->x360_install_, file);
                if (self->forwarder_.display_name.empty())
                    self->forwarder_.display_name = name_from_rom(path);
                self->dirty_ = true;
            },
            true));
    }

    bool has_icon() const
    {
        return forwarder_.has_icon || !assets_.icon_png.empty();
    }
    bool has_background() const
    {
        return (forwarder_.has_backgrounds && !assets_.remove_backgrounds) ||
               !assets_.pic0_dds.empty();
    }
    bool has_music() const
    {
        return (forwarder_.has_music && !assets_.remove_music) || !assets_.music_at9.empty();
    }
    bool has_logo() const
    {
        return (forwarder_.has_logo && !assets_.remove_logo) || !assets_.logo_png.empty();
    }

    void build(Context &context)
    {
        (void)context;
        const int keep = form_.focus_id();
        form_.clear();
        std::vector<std::string> target_names;
        for (const Target &target : targets_)
            target_names.push_back(target.name);

        form_.add_header(editing_ ? "Edit tile" : "New tile");
        // The ROM comes first: picking it also names an unnamed tile. A
        // streaming target has none; its PC and app follow under Launch.
        if (current_target().library != GameLibrary::none)
            form_.add_action(RowRom, "Game").text =
                forwarder_.rom.empty() ? "(none)"
                                       : library_game_name(forwarder_.target, forwarder_.rom);
        else if (!current_target().stream)
            form_.add_action(RowRom, "ROM file").text =
                forwarder_.rom.empty() ? "(none)" : forwarder_.rom;
        form_.add_action(RowName, "Display name").text =
            forwarder_.display_name.empty() ? "(required)" : forwarder_.display_name;
        form_.add_choice(RowTarget, "Target app", target_names, target_index_);
        if (target_is_generic())
            form_.add_action(RowTargetId, "Target title ID").text =
                forwarder_.target.empty() ? "(enter one)" : forwarder_.target;
        form_.add_action(RowTitleId, "Tile ID").text = forwarder_.title_id;

        const bool stream = current_target().stream;
        if (stream || current_target().exit_after_game)
            form_.add_header("Launch");
        if (stream)
        {
            // A streaming client starts an app on a PC, not a ROM.
            // With what the client published, both are picked; without it, typed.
            if (!catalog_.empty())
                form_.add_choice(RowPc, "PC", pc_options(), pc_index_);
            else
                form_.add_action(RowPc, "PC (name or address)").text =
                    forwarder_.pc.empty() ? "(the last one used)" : forwarder_.pc;
            hui::ui::FormRow &app = form_.add_action(RowApp, "App on that PC");
            app.text = forwarder_.app.empty() ? "(required)" : forwarder_.app;
            app.chevron = selected_pc() != nullptr && !selected_pc()->apps.empty();
        }
        if (current_target().library == GameLibrary::retroarch)
        {
            const std::string core = selected_retroarch_core();
            form_.add_action(RowCore, "Core").text =
                core.empty() ? "Auto (detect)" : retroarch_core_display_name(core);
        }
        if (current_target().exit_after_game)
            form_.add_toggle(RowExit, stream ? "Exit after the stream" : "Exit after quitting game",
                             forwarder_.exit_after_game);

        form_.add_header("Presentation");
        if (!context.settings.steamgriddb_key.empty())
            form_.add_action(RowAutoArt, "Auto-fill art").text = "SteamGridDB";
        form_.add_action(RowIcon, "Tile icon").text = has_icon() ? "set" : "(required)";
        std::string badge_label;
        if (forwarder_.badge.empty())
        {
            const char *def = default_badge_for_target(forwarder_.target);
            badge_label =
                def != nullptr ? ("Auto (" + badge_display_name(def) + ")") : "Auto (none)";
        }
        else
            badge_label = badge_display_name(forwarder_.badge);
        form_.add_action(RowBadge, "Platform badge").text = badge_label;
        form_.add_action(RowBackground, "Backgrounds").text =
            has_background() ? "set" : "(optional)";
        form_.add_action(RowLogo, "Home logo").text = has_logo() ? "set" : "(optional)";
        form_.add_action(RowDescription, "Description").text =
            forwarder_.description.empty() ? "(optional)" : "set";
        form_.add_action(RowMusic, "Selection music").text = has_music() ? "set" : "(optional)";
        if (has_background() || has_logo() || has_music() || !forwarder_.description.empty() ||
            (!editing_ && has_icon()))
        {
            hui::ui::FormRow &clr = form_.add_action(RowClearArt, "Clear art...");
            clr.danger = true;
        }

        if (ra::supports_retroachievements(forwarder_.target))
        {
            form_.add_header("RetroAchievements");
            if (!editing_)
            {
                form_.add_toggle(RowTrophies, "Generate PS5 trophies", ra_create_trophies_);
                if (ra_create_trophies_)
                {
                    form_.add_action(RowTrophiesId, "RA Game ID").text =
                        ra_override_id_ != 0 ? ("#" + std::to_string(ra_override_id_)) : "(auto)";
                }
            }
            else
            {
                ra::TileTrophyState st;
                const bool synced = ra::load_tile_state(
                    context.settings.forwarders_root + "/" + forwarder_.title_id, st);
                std::string sync_label = "Generate & sync";
                if (ra_syncing_)
                    sync_label = "Syncing...";
                else if (synced)
                    sync_label = "Synced (" + std::to_string(st.unlocked_count) + "/" +
                                 std::to_string(st.trophy_count) + ")";
                form_.add_action(RowTrophies, "PS5 Trophies").text = sync_label;
                const std::uint32_t shown_id = ra_override_id_ != 0 ? ra_override_id_
                                                                    : (synced ? st.ra_game_id : 0);
                form_.add_action(RowTrophiesId, "RA Game ID").text =
                    shown_id != 0 ? ("#" + std::to_string(shown_id)) : "(auto)";
                if (synced)
                {
                    hui::ui::FormRow &rem =
                        form_.add_action(RowTrophiesRemove, "Remove PS5 trophies");
                    rem.danger = true;
                    rem.chevron = false;
                }
            }
        }

        form_.add_header("");
        form_.add_action(RowGenerate, editing_ ? "Save tile" : "Create tile").chevron =
            false;
        if (editing_)
        {
            hui::ui::FormRow &del = form_.add_action(RowDelete, "Delete tile");
            del.danger = true;
        }
        if (keep != 0)
            form_.focus_row(keep, true);
    }

    void save(Context &context, hui::ui::Feedback &feedback)
    {
        forwarder_.exit_after_game = current_target().exit_after_game && forwarder_.exit_after_game;
        if (forwarder_.display_name.empty())
        {
            toasts_.push(hui::ui::StatusKind::warning, "A display name is required");
            return;
        }
        if (forwarder_.target.empty())
        {
            toasts_.push(hui::ui::StatusKind::warning, "A target title ID is required");
            return;
        }
        if (is_stream_target(forwarder_.target) && forwarder_.app.empty())
        {
            toasts_.push(hui::ui::StatusKind::warning, "The app to start is required",
                         "Its name as ProsperoLight's Games page shows it.");
            return;
        }
        if (!has_icon())
        {
            toasts_.push(hui::ui::StatusKind::warning, "A tile icon is required");
            return;
        }
        Assets stamped_assets;
        const Assets *write_assets = &assets_;
        if (context.settings.icon_badge && !assets_.icon_png.empty())
        {
            stamped_assets = assets_;
            stamped_assets.icon_png = stamp_platform_badge_png(
                assets_.icon_png, forwarder_.target, paths::assets() + "/badges",
                forwarder_.badge);
            write_assets = &stamped_assets;
        }
        const std::string direct_template =
            context.settings.direct_launch ? context.direct_template_root : std::string{};
        const WriteResult result =
            write_forwarder(context.settings.forwarders_root, context.app_template_root,
                            forwarder_, *write_assets, direct_template);
        stamped_assets = {};
        if (result.ok)
        {
            hui::sys::log("[FWD] ui-generate title=%s name=\"%s\" ok=1",
                          forwarder_.title_id.c_str(), forwarder_.display_name.c_str());
            if (editing_ && media_changed_)
                uninstall_ps5_title(forwarder_.title_id);
            std::string attached_npwr;
            if (!editing_ && ra::supports_retroachievements(forwarder_.target))
            {
                if (ra_create_trophies_)
                {
                    // Free heavy media buffers before building TROPHY.UCP on the 128 MiB app heap.
                    assets_ = {};
                    existing_tiles_.clear();
                    existing_tiles_.shrink_to_fit();
                    games_.clear();
                    games_.shrink_to_fit();
                    wiz_stream_apps_.clear();
                    wiz_stream_apps_.shrink_to_fit();
                    editing_ = true;
                    ra_pop_after_sync_ = true;
                    start_ra_sync(context, ra_override_id_);
                    return;
                }
                (void)ra::try_attach_existing_trophy_set(forwarder_,
                                                         context.settings.forwarders_root,
                                                         attached_npwr);
            }
            feedback.play(hui::audio::Cue::complete);
            context.pending_toast_kind = hui::ui::StatusKind::success;
            context.pending_toast_title =
                (editing_ ? "Saved " : "Created ") + forwarder_.display_name;
            context.pending_toast_detail =
                forwarder_.title_id +
                (attached_npwr.empty()
                     ? (editing_ ? " updated on Home Screen" : " added to Home Screen")
                     : (" \xC2\xB7 Attached trophies (" + attached_npwr + ")"));
            context.pop(); // back to home, which rescans on enter
        }
        else
        {
            toasts_.push(hui::ui::StatusKind::danger, "Could not write tile", result.error);
        }
    }

    void update(Context &context, const hui::InputFrame &input, float dt,
                hui::ui::Feedback &feedback) override
    {
        age_ += dt;
        clock_ += dt;
        poll_convert(context);
        poll_delete(context, feedback);
        poll_ra_sync(context, feedback);
        poll_autofill(context, feedback);
        refresh_preview(context);
        if (converting_ || deleting_ || ra_syncing_ || autofilling_)
        {
            dialog_.update(dt);
            toasts_.update(dt, feedback);
            return;
        }
        if (prompt_.is_open())
        {
            const hui::ui::Event event = prompt_.handle(input, feedback);
            if (event == hui::ui::Event::activated)
                apply_prompt(context, prompt_.text());
            if (event == hui::ui::Event::activated || event == hui::ui::Event::cancelled)
                prompting_ = Prompting::none;
            prompt_.update(dt);
            toasts_.update(dt, feedback);
            return;
        }
        // Keep animating the prompt's fade-out after it closes, so the
        // keyboard actually disappears (visible() depends on the fade).
        prompt_.update(dt);
        if (dialog_.is_open())
        {
            const hui::ui::Event event = dialog_.handle(input, feedback);
            if (event == hui::ui::Event::activated && dialog_.choice() == 1)
            {
                if (dialog_kind_ == DialogKind::remove_trophies)
                {
                    std::string removed_id;
                    std::string err;
                    const std::string tile_dir =
                        context.settings.forwarders_root + "/" + forwarder_.title_id;
                    if (ra::remove_forwarder_trophies(tile_dir, removed_id, err))
                    {
                        ra_override_id_ = 0;
                        feedback.play(hui::audio::Cue::complete);
                        toasts_.push(hui::ui::StatusKind::success,
                                     "Removed PS5 trophies (" + removed_id + ")",
                                     "Restart PS5 if the set is still cached in Profile.");
                    }
                    else
                    {
                        feedback.play(hui::audio::Cue::error);
                        toasts_.push(hui::ui::StatusKind::danger, "Could not remove PS5 trophies",
                                     err);
                    }
                    dialog_kind_ = DialogKind::none;
                    build(context);
                }
                else
                {
                    dialog_kind_ = DialogKind::none;
                    start_delete(context.settings.forwarders_root, forwarder_.title_id);
                }
                dialog_.update(dt);
                toasts_.update(dt, feedback);
                return;
            }
            if (event == hui::ui::Event::activated || event == hui::ui::Event::cancelled)
                dialog_kind_ = DialogKind::none;
            dialog_.update(dt);
            toasts_.update(dt, feedback);
            return;
        }
        // Keep animating the dialog's fade-out after it closes, so the overlay
        // actually disappears when Cancel or Circle is pressed.
        dialog_.update(dt);

        if (choose_game_file_) // asked for from the game list
        {
            choose_game_file_ = false;
            open_game_file(context);
            return;
        }
        if (ra_start_pending_)
        {
            ra_start_pending_ = false;
            start_ra_sync(context, ra_override_id_);
            return;
        }
        if (ra_prompt_pending_)
        {
            ra_prompt_pending_ = false;
            open_prompt(Prompting::ra_game_id, "Enter RA Game ID (e.g. 19265)", "", feedback);
            return;
        }
        if (type_app_) // asked for from the app list
        {
            type_app_ = false;
            open_prompt(Prompting::app, "App name, as ProsperoLight shows it", forwarder_.app,
                        feedback);
            return;
        }
        if (wizard_step_ == 1)
        {
            update_wizard_step1(context, input, dt, feedback);
            return;
        }
        if (input.is_pressed(hui::Action::back))
        {
            if (!editing_)
            {
                wizard_step_ = 1;
                age_ = 0.0f;
                feedback.play(hui::audio::Cue::back);
                return;
            }
            context.pop();
            return;
        }
        if (input.is_pressed(hui::Action::north)) // Triangle: save from anywhere in the form
        {
            save(context, feedback);
            return;
        }
        if (input.is_pressed(hui::Action::west)) // Square: 1-click Auto-fill art
        {
            start_autofill_art(context, feedback);
            return;
        }

        const hui::ui::Event event = form_.handle(input, feedback);
        if (event == hui::ui::Event::changed && form_.changed_id() == RowTarget)
        {
            target_index_ = form_.choice_index(RowTarget);
            if (!target_is_generic())
                forwarder_.target = current_target().title_id;
            else
            {
                for (const Target &t : known_targets())
                {
                    if (t.title_id[0] != '\0' && forwarder_.target == t.title_id)
                    {
                        forwarder_.target.clear();
                        break;
                    }
                }
            }
            sync_stream();
            build(context);
        }
        else if (event == hui::ui::Event::changed && form_.changed_id() == RowPc)
        {
            pc_index_ = form_.choice_index(RowPc);
            const StreamPc *pc = selected_pc();
            forwarder_.pc = pc != nullptr ? stream_pc_argument(catalog_, *pc) : pc_custom_value_;
            // An app of the PC left behind means nothing on this one.
            bool listed = pc == nullptr;
            if (pc != nullptr)
                for (const StreamApp &app : pc->apps)
                    listed = listed || app.name == forwarder_.app;
            if (!listed)
                forwarder_.app.clear();
            dirty_ = true;
            build(context);
        }
        else if (event == hui::ui::Event::changed && form_.changed_id() == RowExit)
        {
            forwarder_.exit_after_game = form_.toggle_value(RowExit);
        }
        else if (event == hui::ui::Event::changed && form_.changed_id() == RowTrophies)
        {
            ra_create_trophies_ = form_.toggle_value(RowTrophies);
            build(context);
        }
        else if (event == hui::ui::Event::activated)
        {
            on_action(context, form_.focus_id(), feedback);
        }
        form_.update(dt);
        toasts_.update(dt, feedback);
    }

    void on_action(Context &context, int id, hui::ui::Feedback &feedback)
    {
        switch (id)
        {
        case RowName:
            open_prompt(Prompting::name, "Display name", forwarder_.display_name, feedback);
            break;
        case RowTargetId:
            open_prompt(Prompting::target_id, "Target title ID (PPSA99008)", forwarder_.target,
                        feedback);
            break;
        case RowTitleId:
            open_prompt(Prompting::title_id, "Tile ID", forwarder_.title_id, feedback);
            break;
        case RowPc:
            open_prompt(Prompting::pc, "PC name or address (empty: the last one used)",
                        forwarder_.pc, feedback);
            break;
        case RowApp:
            if (const StreamPc *pc = selected_pc(); pc != nullptr && !pc->apps.empty())
            {
                EditScreen *self = this;
                context.push(make_app_picker_screen(context, *pc,
                                                    [self](const StreamApp *app)
                                                    {
                                                        if (app != nullptr)
                                                            self->pick_app(*app);
                                                        else
                                                            self->type_app_ = true;
                                                    }));
                break;
            }
            open_prompt(Prompting::app, "App name, as ProsperoLight shows it", forwarder_.app,
                        feedback);
            break;
        case RowRom:
        {
            if (current_target().library != GameLibrary::none)
            {
                open_game_list(context);
                break;
            }
            EditScreen *self = this;
            context.push(make_file_picker_screen(
                context, "/data", {},
                [self](const std::string &path)
                {
                    self->forwarder_.rom = rom_path_for(self->forwarder_.target, path);
                    if (self->forwarder_.display_name.empty())
                        self->forwarder_.display_name = name_from_rom(self->forwarder_.rom);
                    self->dirty_ = true;
                }));
            break;
        }
        case RowCore:
            open_core_list(context);
            break;
        case RowAutoArt:
            start_autofill_art(context, feedback);
            break;
        case RowIcon:
        {
            EditScreen *self = this;
            context.push(make_art_screen(context, ArtKind::icon, forwarder_.display_name,
                                         [self](std::vector<unsigned char> bytes)
                                         {
                                             self->assets_.icon_png = std::move(bytes);
                                             self->icon_from_poster_ = false;
                                             self->dirty_ = true;
                                             self->icon_dirty_ = true;
                                         }));
            break;
        }
        case RowBadge:
            open_badge_list(context);
            break;
        case RowBackground:
        {
            EditScreen *self = this;
            context.push(make_art_screen(context, ArtKind::background, forwarder_.display_name,
                                         [self](std::vector<unsigned char> bytes)
                                         {
                                             self->assets_.pic0_dds = bytes;
                                             self->assets_.pic1_dds = std::move(bytes);
                                             self->assets_.remove_backgrounds = false;
                                             self->dirty_ = true;
                                             self->background_dirty_ = true;
                                         }));
            break;
        }
        case RowLogo:
        {
            EditScreen *self = this;
            context.push(make_art_screen(context, ArtKind::logo, forwarder_.display_name,
                                         [self](std::vector<unsigned char> bytes)
                                         {
                                             self->assets_.logo_png = std::move(bytes);
                                             self->assets_.remove_logo = false;
                                             self->dirty_ = true;
                                             self->logo_changed_ = true;
                                         }));
            break;
        }
        case RowDescription:
            open_prompt(Prompting::description, "Home Screen description (optional)",
                        forwarder_.description, feedback);
            break;
        case RowMusic:
        {
            EditScreen *self = this;
            context.push(make_music_source_screen(
                context, forwarder_.display_name,
                [self](const std::string &path)
                {
                    std::vector<unsigned char> bytes;
                    if (!read_whole_file(path, bytes))
                        return;
                    const bool is_at9 =
                        path.size() > 4 && path.compare(path.size() - 4, 4, ".at9") == 0;
                    if (is_at9)
                    {
                        self->assets_.music_at9 = std::move(bytes);
                        self->assets_.remove_music = false;
                        self->dirty_ = true;
                        self->music_dirty_ = true;
                    }
                    else
                    {
                        // Non-AT9 audio is converted online, as the site does.
                        const std::size_t slash = path.find_last_of('/');
                        self->start_convert(std::move(bytes), slash == std::string::npos
                                                                  ? path
                                                                  : path.substr(slash + 1));
                    }
                },
                [self](std::vector<unsigned char> at9)
                {
                    // Theme music found online arrives already converted.
                    self->assets_.music_at9 = std::move(at9);
                    self->assets_.remove_music = false;
                    self->dirty_ = true;
                    self->music_dirty_ = true;
                }));
            break;
        }
        case RowClearArt:
            open_clear_art_list(context);
            break;
        case RowTrophies:
            if (editing_)
                start_ra_sync(context, ra_override_id_);
            break;
        case RowTrophiesId:
        {
            ra::TileTrophyState st;
            const bool synced = ra::load_tile_state(
                context.settings.forwarders_root + "/" + forwarder_.title_id, st);
            const std::uint32_t cur = ra_override_id_ != 0 ? ra_override_id_
                                                           : (synced ? st.ra_game_id : 0);
            open_prompt(Prompting::ra_game_id, "RetroAchievements Game ID (e.g. 19265)",
                        cur != 0 ? std::to_string(cur) : "", feedback);
            break;
        }
        case RowTrophiesRemove:
        {
            ra::TileTrophyState st;
            const bool synced = ra::load_tile_state(
                context.settings.forwarders_root + "/" + forwarder_.title_id, st);
            dialog_kind_ = DialogKind::remove_trophies;
            dialog_.open({hui::ui::StatusKind::danger,
                          "Remove PS5 trophy set?",
                          (synced ? st.np_comm_id + " (" + st.game_title + ")\n" : std::string{}) +
                              "Your RetroAchievements account will not be affected.",
                          {{"Cancel", hui::ui::ButtonKind::secondary, false},
                           {"Remove", hui::ui::ButtonKind::primary, true}},
                          0},
                         feedback);
            break;
        }
        case RowGenerate:
            save(context, feedback);
            break;
        case RowDelete:
            dialog_kind_ = DialogKind::delete_forwarder;
            dialog_.open({hui::ui::StatusKind::danger,
                          "Delete this tile?",
                          forwarder_.display_name + "\n" + forwarder_.title_id,
                          {{"Cancel", hui::ui::ButtonKind::secondary, false},
                           {"Delete", hui::ui::ButtonKind::primary, true}},
                          0},
                         feedback);
            break;
        default:
            break;
        }
    }

    // ---- 1-click Auto-Fill Art (SteamGridDB worker thread) ----------------
    void start_autofill_art(Context &context, hui::ui::Feedback &feedback)
    {
        if (autofilling_)
            return;
        if (context.settings.steamgriddb_key.empty())
        {
            feedback.play(hui::audio::Cue::error);
            toasts_.push(hui::ui::StatusKind::warning, "SteamGridDB API key missing");
            return;
        }
        const std::string query = !forwarder_.display_name.empty()
                                      ? forwarder_.display_name
                                      : library_game_name(forwarder_.target, forwarder_.rom);
        if (query.empty())
        {
            feedback.play(hui::audio::Cue::error);
            toasts_.push(hui::ui::StatusKind::warning, "Enter a display name first");
            return;
        }
        join_autofill();
        {
            std::lock_guard<std::mutex> lock(autofill_mutex_);
            autofill_key_ = context.settings.steamgriddb_key;
            autofill_query_ = query;
            autofill_status_ = "Searching SteamGridDB for " + query + "...";
            autofill_icon_.clear();
            autofill_dds_.clear();
            autofill_logo_.clear();
            autofill_desc_.clear();
            autofill_game_name_.clear();
            autofill_error_.clear();
        }
        autofill_done_.store(false);
        autofilling_ = true;
        feedback.play(hui::audio::Cue::select);
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, 2u << 20);
        if (pthread_create(&autofill_thread_, &attr, &EditScreen::autofill_entry, this) == 0)
            autofill_running_ = true;
        else
            autofill_done_.store(true);
        pthread_attr_destroy(&attr);
    }

    static void *autofill_entry(void *arg)
    {
        auto *self = static_cast<EditScreen *>(arg);
        std::string key, query;
        {
            std::lock_guard<std::mutex> lock(self->autofill_mutex_);
            key = self->autofill_key_;
            query = self->autofill_query_;
        }
        auto set_status = [self](const std::string &s)
        {
            std::lock_guard<std::mutex> lock(self->autofill_mutex_);
            self->autofill_status_ = s;
        };

        std::vector<sgdb::Game> games;
        const sgdb::Result sr = sgdb::search(key, query, games);
        if (!sr.ok || games.empty())
        {
            std::lock_guard<std::mutex> lock(self->autofill_mutex_);
            self->autofill_error_ = sr.ok ? ("No SteamGridDB match for \"" + query + "\"") : sr.error;
            self->autofill_done_.store(true);
            return nullptr;
        }
        const sgdb::Game &game = games.front();

        std::vector<unsigned char> icon_png;
        {
            set_status("Fetching icon for " + game.name + "...");
            std::vector<sgdb::Asset> icons;
            if (sgdb::assets(key, sgdb::Kind::icon, game.id, icons).ok && !icons.empty())
            {
                std::vector<unsigned char> raw;
                if (sgdb::download(icons.front().url, raw).ok && !raw.empty())
                    icon_png = make_icon_png(raw.data(), raw.size());
            }
        }

        std::vector<unsigned char> bg_dds;
        {
            set_status("Fetching background for " + game.name + "...");
            std::vector<sgdb::Asset> heroes;
            if (sgdb::assets(key, sgdb::Kind::background, game.id, heroes).ok && !heroes.empty())
            {
                std::vector<unsigned char> raw;
                if (sgdb::download(heroes.front().url, raw).ok && !raw.empty())
                {
                    set_status("Encoding background for PS5...");
                    bg_dds = make_background_dds(raw.data(), raw.size());
                }
            }
        }

        std::vector<unsigned char> logo_png;
        {
            set_status("Fetching logo for " + game.name + "...");
            std::vector<sgdb::Asset> logos;
            if (sgdb::assets(key, sgdb::Kind::logo, game.id, logos).ok && !logos.empty())
            {
                std::vector<unsigned char> raw;
                if (sgdb::download(logos.front().url, raw).ok && !raw.empty())
                    logo_png = make_logo_png(raw.data(), raw.size());
            }
        }

        std::string desc_text;
        {
            set_status("Fetching description for " + game.name + "...");
            desc_text = net::fetch_game_description(game.name);
        }

        {
            std::lock_guard<std::mutex> lock(self->autofill_mutex_);
            self->autofill_game_name_ = game.name;
            self->autofill_icon_ = std::move(icon_png);
            self->autofill_dds_ = std::move(bg_dds);
            self->autofill_logo_ = std::move(logo_png);
            self->autofill_desc_ = std::move(desc_text);
            if (self->autofill_icon_.empty() && self->autofill_dds_.empty() &&
                self->autofill_logo_.empty() && self->autofill_desc_.empty())
                self->autofill_error_ = "No art or description found for " + game.name;
        }
        self->autofill_done_.store(true);
        return nullptr;
    }

    void join_autofill()
    {
        if (autofill_running_)
        {
            pthread_join(autofill_thread_, nullptr);
            autofill_running_ = false;
        }
    }

    void poll_autofill(Context &context, hui::ui::Feedback &feedback)
    {
        if (!autofilling_ || !autofill_done_.load())
            return;
        join_autofill();
        autofilling_ = false;
        std::vector<unsigned char> icon_png, bg_dds, logo_png;
        std::string game_name, desc_text, err;
        {
            std::lock_guard<std::mutex> lock(autofill_mutex_);
            icon_png = std::move(autofill_icon_);
            bg_dds = std::move(autofill_dds_);
            logo_png = std::move(autofill_logo_);
            desc_text = std::move(autofill_desc_);
            game_name = std::move(autofill_game_name_);
            err = std::move(autofill_error_);
            autofill_status_.clear();
        }
        if (!icon_png.empty() || !bg_dds.empty() || !logo_png.empty() || !desc_text.empty())
        {
            std::string got;
            if (!icon_png.empty())
            {
                assets_.icon_png = std::move(icon_png);
                icon_from_poster_ = false;
                icon_dirty_ = true;
                got = "Icon";
            }
            if (!bg_dds.empty())
            {
                assets_.pic0_dds = bg_dds;
                assets_.pic1_dds = std::move(bg_dds);
                assets_.remove_backgrounds = false;
                background_dirty_ = true;
                got += got.empty() ? "Background" : " + BG";
            }
            if (!logo_png.empty())
            {
                assets_.logo_png = std::move(logo_png);
                assets_.remove_logo = false;
                logo_changed_ = true;
                got += got.empty() ? "Logo" : " + Logo";
            }
            if (!desc_text.empty() && forwarder_.description.empty())
            {
                forwarder_.description = std::move(desc_text);
                got += got.empty() ? "Desc" : " + Desc";
            }
            dirty_ = true;
            build(context);
            feedback.play(hui::audio::Cue::complete);
            toasts_.push(hui::ui::StatusKind::success, "Auto-filled " + got, game_name);
        }
        else
        {
            feedback.play(hui::audio::Cue::error);
            toasts_.push(hui::ui::StatusKind::warning, "Could not auto-fill art", err);
        }
    }

    // ---- online AT9 conversion (worker thread) ----------------------------
    void start_convert(std::vector<unsigned char> audio, std::string name)
    {
        join_convert();
        {
            std::lock_guard<std::mutex> lock(convert_mutex_);
            convert_in_ = std::move(audio);
            convert_name_ = std::move(name);
            convert_out_.clear();
            convert_error_.clear();
        }
        convert_done_.store(false);
        converting_ = true;
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, 2u << 20);
        if (pthread_create(&convert_thread_, &attr, &EditScreen::convert_entry, this) == 0)
            convert_running_ = true;
        else
            convert_done_.store(true);
        pthread_attr_destroy(&attr);
    }

    static void *convert_entry(void *arg)
    {
        auto *self = static_cast<EditScreen *>(arg);
        std::vector<unsigned char> audio;
        std::string name;
        {
            std::lock_guard<std::mutex> lock(self->convert_mutex_);
            audio = self->convert_in_;
            name = self->convert_name_;
        }
        std::vector<unsigned char> at9;
        std::string error;
        const bool ok = net::convert_to_at9(audio, name, at9, error);
        std::lock_guard<std::mutex> lock(self->convert_mutex_);
        if (ok)
            self->convert_out_ = std::move(at9);
        else
            self->convert_error_ = error;
        self->convert_done_.store(true);
        return nullptr;
    }

    void join_convert()
    {
        if (convert_running_)
        {
            pthread_join(convert_thread_, nullptr);
            convert_running_ = false;
        }
    }

    void poll_convert(Context &context)
    {
        if (!converting_ || !convert_done_.load())
            return;
        join_convert();
        converting_ = false;
        std::lock_guard<std::mutex> lock(convert_mutex_);
        if (!convert_out_.empty())
        {
            // The forwarder format holds at most ~87 s of selection music.
            assets_.music_at9 = at9::trim(convert_out_, at9::kMaxMusicSeconds);
            assets_.remove_music = false;
            convert_out_.clear();
            dirty_ = true;
            music_dirty_ = true;
            toasts_.push(hui::ui::StatusKind::success, "Audio converted to ATRAC9");
            build(context);
        }
        else
        {
            toasts_.push(hui::ui::StatusKind::danger, "Could not convert audio",
                         convert_error_.empty() ? "Use a pre-made .at9 file." : convert_error_);
        }
    }

    // ---- forwarder deletion (worker thread) -------------------------------
    void start_delete(std::string root, std::string title_id)
    {
        join_delete();
        delete_root_ = std::move(root);
        delete_title_id_ = std::move(title_id);
        delete_ok_ = false;
        delete_done_.store(false);
        deleting_ = true;
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, 2u << 20);
        if (pthread_create(&delete_thread_, &attr, &EditScreen::delete_entry, this) == 0)
            delete_running_ = true;
        else
        {
            delete_ok_ = remove_forwarder(delete_root_, delete_title_id_);
            delete_done_.store(true);
        }
        pthread_attr_destroy(&attr);
    }

    static void *delete_entry(void *arg)
    {
        auto *self = static_cast<EditScreen *>(arg);
        self->delete_ok_ = remove_forwarder(self->delete_root_, self->delete_title_id_);
        self->delete_done_.store(true);
        return nullptr;
    }

    void join_delete()
    {
        if (delete_running_)
        {
            pthread_join(delete_thread_, nullptr);
            delete_running_ = false;
        }
    }

    void poll_delete(Context &context, hui::ui::Feedback &feedback)
    {
        if (!deleting_ || !delete_done_.load())
            return;
        join_delete();
        deleting_ = false;
        const std::string name =
            forwarder_.display_name.empty() ? forwarder_.title_id : forwarder_.display_name;
        if (delete_ok_)
        {
            feedback.play(hui::audio::Cue::complete);
            context.pending_toast_kind = hui::ui::StatusKind::success;
            context.pending_toast_title = "Deleted " + name;
            context.pending_toast_detail = forwarder_.title_id + " removed from Home Screen";
            context.pop();
        }
        else
        {
            feedback.play(hui::audio::Cue::error);
            toasts_.push(hui::ui::StatusKind::danger, "Could not delete " + name,
                         forwarder_.title_id);
        }
    }

    // ---- RetroAchievements PS5 Trophy2 sync (worker thread) ---------------
    void start_ra_sync(Context &context, std::uint32_t explicit_game_id)
    {
        join_ra_sync();
        {
            std::lock_guard<std::mutex> lock(ra_mutex_);
            ra_req_forwarder_ = forwarder_;
            ra_req_root_ = context.settings.forwarders_root;
            ra_req_settings_ = context.settings;
            ra_req_game_id_ = explicit_game_id;
            ra_status_ = "Connecting to RetroAchievements...";
            ra_result_ = {};
        }
        ra_done_.store(false);
        ra_syncing_ = true;
        build(context);
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, 2u << 20);
        if (pthread_create(&ra_thread_, &attr, &EditScreen::ra_sync_entry, this) == 0)
            ra_running_ = true;
        else
            ra_done_.store(true);
        pthread_attr_destroy(&attr);
    }

    static void *ra_sync_entry(void *arg)
    {
        auto *self = static_cast<EditScreen *>(arg);
        Forwarder f;
        std::string root;
        Settings settings;
        std::uint32_t gid = 0;
        {
            std::lock_guard<std::mutex> lock(self->ra_mutex_);
            f = self->ra_req_forwarder_;
            root = self->ra_req_root_;
            settings = self->ra_req_settings_;
            gid = self->ra_req_game_id_;
        }
        ra::SyncResult res = ra::sync_forwarder_trophies(
            f, root, settings, gid,
            [self](const std::string &status)
            {
                std::lock_guard<std::mutex> lock(self->ra_mutex_);
                self->ra_status_ = status;
            });
        {
            std::lock_guard<std::mutex> lock(self->ra_mutex_);
            self->ra_result_ = std::move(res);
        }
        self->ra_done_.store(true);
        return nullptr;
    }

    void join_ra_sync()
    {
        if (ra_running_)
        {
            pthread_join(ra_thread_, nullptr);
            ra_running_ = false;
        }
    }

    void poll_ra_sync(Context &context, hui::ui::Feedback &feedback)
    {
        if (!ra_syncing_ || !ra_done_.load())
            return;
        join_ra_sync();
        ra_syncing_ = false;
        ra::SyncResult res;
        {
            std::lock_guard<std::mutex> lock(ra_mutex_);
            res = std::move(ra_result_);
            ra_status_.clear();
        }
        if (res.ok)
        {
            ra_override_id_ = res.ra_game_id;
            feedback.play(hui::audio::Cue::complete);
            std::string detail = res.np_comm_id;
            if (res.newly_unlocked > 0)
                detail += " (+" + std::to_string(res.newly_unlocked) + " unlocked)";
            else
                detail += " — restart PS5 if new set isn't listed yet";
            toasts_.push(hui::ui::StatusKind::success,
                         "PS5 Trophies synced: " + std::to_string(res.unlocked_count) + "/" +
                             std::to_string(res.trophy_count),
                         detail);
            if (ra_pop_after_sync_)
            {
                ra_pop_after_sync_ = false;
                context.pending_toast_kind = hui::ui::StatusKind::success;
                context.pending_toast_title = "Created " + forwarder_.display_name;
                context.pending_toast_detail =
                    forwarder_.title_id + " \xC2\xB7 Trophies " +
                    std::to_string(res.unlocked_count) + "/" + std::to_string(res.trophy_count) +
                    " (" + res.np_comm_id + ")";
                context.pop();
                return;
            }
        }
        else if (res.needs_game_id)
        {
            if (!res.candidates.empty())
            {
                open_ra_candidate_list(context, std::move(res.candidates));
            }
            else
            {
                feedback.play(hui::audio::Cue::error);
                open_prompt(Prompting::ra_game_id,
                            "Could not auto-match — enter RA Game ID (e.g. 19265)", "", feedback);
            }
        }
        else
        {
            ra_pop_after_sync_ = false;
            feedback.play(hui::audio::Cue::error);
            toasts_.push(hui::ui::StatusKind::danger, "Could not sync PS5 Trophies", res.error);
        }
        build(context);
    }

    bool dev_inject_text(Context &context, const std::string &text) override
    {
        if (!prompt_.is_open())
            return false;
        apply_prompt(context, text);
        prompting_ = Prompting::none;
        prompt_.dismiss();
        return true;
    }

    void open_prompt(Prompting kind, const std::string &title, const std::string &initial,
                     hui::ui::Feedback &feedback)
    {
        prompting_ = kind;
        prompt_.set_title(title);
        prompt_.style.max_length =
            kind == Prompting::description ? 180
            : (kind == Prompting::name || kind == Prompting::pc || kind == Prompting::app ? 60 : 9);
        prompt_.open(feedback, initial);
    }

    void apply_prompt(Context &context, const std::string &value)
    {
        switch (prompting_)
        {
        case Prompting::name:
            forwarder_.display_name = value;
            break;
        case Prompting::target_id:
            forwarder_.target = value;
            break;
        case Prompting::pc:
            forwarder_.pc = value;
            break;
        case Prompting::app:
            forwarder_.app = value;
            break;
        case Prompting::description:
            forwarder_.description = value;
            break;
        case Prompting::title_id:
            if (valid_title_id(value))
                forwarder_.title_id = value;
            else
                toasts_.push(hui::ui::StatusKind::warning, "Title ID must be PPSA + 5 digits");
            break;
        case Prompting::ra_game_id:
        {
            const unsigned long parsed = std::strtoul(value.c_str(), nullptr, 10);
            if (parsed > 0 && parsed <= 0xFFFFFFFFul)
            {
                ra_override_id_ = static_cast<std::uint32_t>(parsed);
                if (editing_)
                    start_ra_sync(context, ra_override_id_);
            }
            else if (value.empty())
            {
                ra_override_id_ = 0;
            }
            else
            {
                toasts_.push(hui::ui::StatusKind::warning, "Enter a numeric RA Game ID");
            }
            break;
        }
        case Prompting::none:
            break;
        }
        build(context);
    }

    void open_ra_candidate_list(Context &context, std::vector<ra::GameCandidate> cands)
    {
        ra_candidates_ = std::move(cands);
        PickList list;
        list.heading = "Select RetroAchievements game";
        list.caption = "No exact match for \"" + forwarder_.display_name + "\" — pick a match";
        list.no_art = "RA";

        for (const ra::GameCandidate &c : ra_candidates_)
        {
            PickItem item;
            item.title = c.title;
            item.value = "#" + std::to_string(c.ra_game_id);
            item.subtitle = c.num_achievements > 0
                                ? (std::to_string(c.num_achievements) + " achievements")
                                : "RetroAchievements set";
            list.items.push_back(std::move(item));
        }
        PickItem manual;
        manual.title = "Enter RA Game ID manually...";
        manual.value = "Manual";
        manual.subtitle = "Type the numeric ID from retroachievements.org";
        list.items.push_back(std::move(manual));

        EditScreen *self = this;
        const std::size_t count = ra_candidates_.size();
        context.push(make_list_picker_screen(
            context, std::move(list),
            [self, count](int index)
            {
                if (index >= 0 && static_cast<std::size_t>(index) < count)
                {
                    self->ra_override_id_ =
                        self->ra_candidates_[static_cast<std::size_t>(index)].ra_game_id;
                    self->ra_start_pending_ = true;
                }
                else if (index == static_cast<int>(count))
                {
                    self->ra_prompt_pending_ = true;
                }
            }));
    }

    void open_badge_list(Context &context)
    {
        const std::string badges_dir = paths::assets() + "/badges";
        badges_ = list_platform_badges(badges_dir);

        PickList list;
        list.heading = "Pick a platform badge";
        list.caption = std::to_string(badges_.size()) +
                       " badges (shown on PS5 Home & Library and stamped on new icons)";
        list.no_art = "no badge";

        const char *def = default_badge_for_target(forwarder_.target);
        PickItem auto_item;
        auto_item.title = "Auto";
        auto_item.value = forwarder_.badge.empty() ? "Selected" : "Default";
        auto_item.subtitle =
            def != nullptr ? ("Default for target: " + badge_display_name(def))
                           : "No default badge for this target";
        if (def != nullptr)
        {
            const std::string full = badges_dir + "/" + def;
            auto_item.art = [full]() { return make_badge_preview_png(full); };
        }
        list.items.push_back(std::move(auto_item));

        PickItem none_item;
        none_item.title = "None";
        none_item.value = forwarder_.badge == "none" ? "Selected" : "Off";
        none_item.subtitle = "No platform badge on icon or Home Screen";
        list.items.push_back(std::move(none_item));

        for (const std::string &file : badges_)
        {
            PickItem item;
            item.title = badge_display_name(file);
            if (forwarder_.badge == file)
                item.value = "Selected";
            item.subtitle = file;
            const std::string full = badges_dir + "/" + file;
            item.art = [full]() { return make_badge_preview_png(full); };
            list.items.push_back(std::move(item));
        }

        EditScreen *self = this;
        context.push(make_list_picker_screen(
            context, std::move(list),
            [self](int index)
            {
                if (index == 0)
                    self->forwarder_.badge.clear();
                else if (index == 1)
                    self->forwarder_.badge = "none";
                else if (index >= 2 &&
                         static_cast<std::size_t>(index - 2) < self->badges_.size())
                    self->forwarder_.badge = self->badges_[static_cast<std::size_t>(index - 2)];
                else
                    return;
                self->dirty_ = true;
                self->icon_dirty_ = true;
            }));
    }

    void open_clear_art_list(Context &context)
    {
        enum class ClearKind
        {
            icon,
            background,
            logo,
            music,
            all,
        };
        auto actions = std::make_shared<std::vector<ClearKind>>();
        PickList list;
        list.heading = "Clear art";
        list.caption = "Choose what to remove from this tile";
        list.no_art = "";

        int optional_count = 0;
        if (has_background())
        {
            ++optional_count;
            actions->push_back(ClearKind::background);
            list.items.push_back({"Clear background", "pic0.dds + pic1.dds", "Remove"});
        }
        if (has_logo())
        {
            ++optional_count;
            actions->push_back(ClearKind::logo);
            list.items.push_back({"Clear home logo", "logo.png + app.db", "Remove"});
        }
        if (has_music())
        {
            ++optional_count;
            actions->push_back(ClearKind::music);
            list.items.push_back({"Clear selection music", "snd0.at9", "Remove"});
        }
        if (!editing_ && has_icon())
        {
            actions->push_back(ClearKind::icon);
            list.items.push_back({"Clear tile icon", "Draft icon (icon is required to create)", "Remove"});
        }
        if (optional_count >= 2 || (!editing_ && has_icon() && optional_count >= 1))
        {
            actions->push_back(ClearKind::all);
            list.items.push_back(
                {"Clear all optional art",
                 editing_ ? "Removes background, home logo, and music"
                          : "Removes icon, background, home logo, and music",
                 "All"});
        }
        if (list.items.empty())
            return;

        EditScreen *self = this;
        context.push(make_list_picker_screen(
            context, std::move(list),
            [self, actions](int index)
            {
                if (index < 0 || static_cast<std::size_t>(index) >= actions->size())
                    return;
                const ClearKind kind = (*actions)[static_cast<std::size_t>(index)];
                auto clear_bg = [&]()
                {
                    self->assets_.pic0_dds.clear();
                    self->assets_.pic1_dds.clear();
                    self->assets_.remove_backgrounds = true;
                    if (self->background_tex_ != 0)
                    {
                        glDeleteTextures(1, &self->background_tex_);
                        self->background_tex_ = 0;
                    }
                    self->media_changed_ = true;
                };
                auto clear_logo = [&]()
                {
                    self->assets_.logo_png.clear();
                    self->assets_.remove_logo = true;
                    self->logo_changed_ = true;
                };
                auto clear_music = [&]()
                {
                    self->assets_.music_at9.clear();
                    self->assets_.remove_music = true;
                    if (self->context_->music != nullptr)
                        self->context_->music->stop();
                    self->media_changed_ = true;
                };
                auto clear_icon = [&]()
                {
                    self->assets_.icon_png.clear();
                    self->icon_from_poster_ = false;
                    if (self->icon_tex_ != 0)
                    {
                        glDeleteTextures(1, &self->icon_tex_);
                        self->icon_tex_ = 0;
                    }
                };
                switch (kind)
                {
                case ClearKind::background:
                    clear_bg();
                    self->toasts_.push(hui::ui::StatusKind::info, "Background cleared");
                    break;
                case ClearKind::logo:
                    clear_logo();
                    self->toasts_.push(hui::ui::StatusKind::info, "Home logo cleared");
                    break;
                case ClearKind::music:
                    clear_music();
                    self->toasts_.push(hui::ui::StatusKind::info, "Selection music cleared");
                    break;
                case ClearKind::icon:
                    clear_icon();
                    self->toasts_.push(hui::ui::StatusKind::info, "Tile icon cleared");
                    break;
                case ClearKind::all:
                    clear_bg();
                    clear_logo();
                    clear_music();
                    if (!self->editing_)
                        clear_icon();
                    self->toasts_.push(hui::ui::StatusKind::info, "Art cleared");
                    break;
                }
                self->dirty_ = true;
            }));
    }

    // ---- live preview: icon, background and music ---------------------------

    std::string forwarder_dir(const Context &context) const
    {
        return context.settings.forwarders_root + "/" + forwarder_.title_id;
    }

    void enter(Context &context) override
    {
        if (advance_after_file_pick_)
        {
            advance_after_file_pick_ = false;
            if (!forwarder_.rom.empty())
            {
                wiz_existing_trophy_ = has_installed_trophy(forwarder_.display_name);
                wizard_step_ = 2;
                age_ = 0.0f;
                dirty_ = true;
            }
        }
        if (dirty_)
        {
            build(context);
            dirty_ = false;
        }
        // An existing forwarder's own files, the first time in.
        if (editing_ && !existing_loaded_)
        {
            existing_loaded_ = true;
            const std::string dir = forwarder_dir(context);
            if (forwarder_.has_icon && assets_.icon_png.empty())
                icon_tex_ = load_icon_texture(context.renderer, dir);
            if (forwarder_.has_backgrounds && assets_.pic0_dds.empty())
            {
                std::vector<unsigned char> dds;
                if (read_whole_file(dir + "/sce_sys/pic0.dds", dds))
                    set_background_texture(context, dds);
            }
            if (forwarder_.has_music && assets_.music_at9.empty())
            {
                std::vector<unsigned char> at9;
                if (read_whole_file(dir + "/sce_sys/snd0.at9", at9))
                    play_music(context, at9);
            }
        }
        refresh_preview(context);
    }

    void refresh_preview(Context &context)
    {
        if (icon_dirty_)
        {
            media_changed_ = true;
            icon_dirty_ = false;
            if (icon_tex_ != 0)
            {
                glDeleteTextures(1, &icon_tex_);
                icon_tex_ = 0;
            }
            if (!assets_.icon_png.empty())
            {
                const std::vector<unsigned char> preview_png =
                    context.settings.icon_badge
                        ? stamp_platform_badge_png(assets_.icon_png, forwarder_.target,
                                                   paths::assets() + "/badges", forwarder_.badge)
                        : assets_.icon_png;
                icon_tex_ = upload_image_texture(context.renderer, preview_png.data(),
                                                 preview_png.size());
            }
        }
        if (background_dirty_)
        {
            media_changed_ = true;
            background_dirty_ = false;
            set_background_texture(context, assets_.pic0_dds);
        }
        if (music_dirty_)
        {
            media_changed_ = true;
            music_dirty_ = false;
            play_music(context, assets_.music_at9);
        }
    }

    void set_background_texture(Context &context, const std::vector<unsigned char> &dds)
    {
        if (background_tex_ != 0)
        {
            glDeleteTextures(1, &background_tex_);
            background_tex_ = 0;
        }
        int w = 0;
        int h = 0;
        std::vector<unsigned char> rgba;
        const std::int64_t started = hui::sys::monotonic_us();
        const bool ok = decode_bc7_dds(dds.data(), dds.size(), w, h, rgba, 1920);
        if (ok && w > 0 && h > 0)
            background_tex_ = context.renderer.batch().create_texture(w, h, rgba.data());
        hui::sys::log("[FWD] preview background ok=%d %dx%d in %lld ms", ok ? 1 : 0, w, h,
                      static_cast<long long>((hui::sys::monotonic_us() - started) / 1000));
    }

    void play_music(Context &context, const std::vector<unsigned char> &at9)
    {
        if (context.music == nullptr)
            return;
        const std::int64_t started = hui::sys::monotonic_us();
        const at9::Decoded clip = at9::decode(at9.data(), at9.size());
        const bool playing = clip.ok() && context.music->play(clip);
        hui::sys::log("[FWD] preview music ok=%d frames=%zu rate=%d ch=%d decode_ms=%lld err=%s",
                      playing ? 1 : 0, clip.frames, clip.sample_rate, clip.channels,
                      static_cast<long long>((hui::sys::monotonic_us() - started) / 1000),
                      clip.error.c_str());
        if (!clip.ok())
            toasts_.push(hui::ui::StatusKind::warning, "Could not play the music", clip.error);
    }

    void release_textures()
    {
        if (icon_tex_ != 0)
            glDeleteTextures(1, &icon_tex_);
        if (background_tex_ != 0)
            glDeleteTextures(1, &background_tex_);
        icon_tex_ = 0;
        background_tex_ = 0;
    }

    // ---- 2-Step New Tile Wizard (Step 1: Pick System & Game) ----------------

    void load_installed_trophy_titles()
    {
        installed_trophy_titles_.clear();
        for (const char *path : {"/data/ps5-retro-trophies/trophies.json",
                                 "/data/forwarder-manager/trophy-cards.json"})
        {
            std::vector<unsigned char> raw;
            if (!read_whole_file(path, raw))
                continue;
            const std::string text(reinterpret_cast<const char *>(raw.data()), raw.size());
            json::Value root;
            if (!json::parse(text, root) || !root.is_object())
                continue;
            for (const auto &[k, v] : root.members())
            {
                (void)k;
                if (!v.is_object())
                    continue;
                std::string t;
                if (const json::Value *vt = v.find("title"); vt && vt->is_string())
                    t = vt->as_string();
                else if (const json::Value *vg = v.find("game_title"); vg && vg->is_string())
                    t = vg->as_string();
                const std::string norm = normalize_title_simple(t);
                if (!norm.empty())
                    installed_trophy_titles_.push_back(norm);
            }
            if (!installed_trophy_titles_.empty())
                break;
        }
    }

    bool has_existing_tile(const std::string &rom) const
    {
        if (rom.empty())
            return false;
        for (const Forwarder &t : existing_tiles_)
            if (t.target == forwarder_.target && t.rom == rom)
                return true;
        return false;
    }

    bool has_installed_trophy(const std::string &game_name) const
    {
        if (!ra::supports_retroachievements(forwarder_.target))
            return false;
        const std::string norm = normalize_title_simple(game_name);
        if (norm.empty())
            return false;
        for (const std::string &t : installed_trophy_titles_)
            if (t == norm)
                return true;
        return false;
    }

    void refresh_wizard_games(Context &context)
    {
        games_.clear();
        wiz_stream_apps_.clear();
        wiz_focus_ = 0;
        wiz_scroll_ = 0;

        if (current_target().stream)
        {
            sync_stream();
            if (const StreamPc *pc = selected_pc(); pc != nullptr)
                wiz_stream_apps_ = pc->apps;
            return;
        }
        if (current_target().library == GameLibrary::none)
            return;

        const GameLibrary lib = current_target().library;
        if (lib == GameLibrary::x360)
        {
            x360_install_ = find_x360_install(context.settings.forwarders_root, forwarder_.target);
            games_ = read_x360_library(x360_install_, x360_game_paths(x360_install_));
        }
        else if (lib == GameLibrary::eden)
            games_ = read_eden_library();
        else if (lib == GameLibrary::ecam)
            games_ = read_ecam_library();
        else if (lib == GameLibrary::ps2)
            games_ = read_ps2_library();
        else if (lib == GameLibrary::psswan)
            games_ = read_psswan_library();
        else if (lib == GameLibrary::porpoise)
            games_ = read_porpoise_library();
        else if (lib == GameLibrary::crux2)
            games_ = read_crux2_library();
        else if (lib == GameLibrary::retroarch)
            games_ = read_retroarch_library();
        else if (is_generic_rom_library(lib))
            games_ = read_rom_library(lib);
        else
            games_ = read_psx_library(psx_game_paths(), std::string(kPsxDataRoot) + "/covers");
    }

    int wiz_item_count() const
    {
        if (current_target().stream)
            return static_cast<int>(wiz_stream_apps_.size());
        return static_cast<int>(games_.size());
    }

    bool wiz_has_browse_row() const
    {
        return !current_target().stream;
    }

    int wiz_row_count() const
    {
        // Library items + optional "Browse ROM file manually..." + "Continue without a game"
        return wiz_item_count() + (wiz_has_browse_row() ? 2 : 1);
    }

    void switch_wizard_target(Context &context, int delta, hui::ui::Feedback &feedback)
    {
        if (targets_.empty())
            return;
        const int n = static_cast<int>(targets_.size());
        target_index_ = ((target_index_ + delta) % n + n) % n;
        if (!target_is_generic())
            forwarder_.target = current_target().title_id;
        else
            forwarder_.target.clear();
        forwarder_.rom.clear();
        forwarder_.app.clear();
        forwarder_.display_name.clear();
        if (icon_from_poster_)
        {
            assets_.icon_png.clear();
            icon_from_poster_ = false;
            icon_dirty_ = true;
        }
        refresh_wizard_games(context);
        feedback.play(hui::audio::Cue::tab);
    }

    void update_wizard_step1(Context &context, const hui::InputFrame &input, float dt,
                             hui::ui::Feedback &feedback)
    {
        (void)dt;
        if (input.is_pressed(hui::Action::back))
        {
            context.pop();
            return;
        }
        if (input.is_pressed(hui::Action::page_prev) || input.nav == hui::Direction::left)
        {
            switch_wizard_target(context, -1, feedback);
            return;
        }
        if (input.is_pressed(hui::Action::page_next) || input.nav == hui::Direction::right)
        {
            switch_wizard_target(context, 1, feedback);
            return;
        }
        const int rows = wiz_row_count();
        constexpr int kVisibleRows = 8;
        if (input.nav == hui::Direction::up && wiz_focus_ > 0)
        {
            --wiz_focus_;
            if (wiz_focus_ < wiz_scroll_)
                wiz_scroll_ = wiz_focus_;
            feedback.play(hui::audio::Cue::focus);
        }
        else if (input.nav == hui::Direction::down && wiz_focus_ + 1 < rows)
        {
            ++wiz_focus_;
            if (wiz_focus_ >= wiz_scroll_ + kVisibleRows)
                wiz_scroll_ = wiz_focus_ - kVisibleRows + 1;
            feedback.play(hui::audio::Cue::focus);
        }
        if (input.is_pressed(hui::Action::confirm))
        {
            const int items = wiz_item_count();
            if (wiz_focus_ < items)
            {
                forwarder_.display_name.clear();
                if (icon_from_poster_)
                {
                    assets_.icon_png.clear();
                    icon_from_poster_ = false;
                    icon_dirty_ = true;
                }
                if (current_target().stream)
                {
                    pick_app(wiz_stream_apps_[static_cast<std::size_t>(wiz_focus_)]);
                    wiz_existing_trophy_ = false;
                }
                else
                {
                    const LibraryGame &g = games_[static_cast<std::size_t>(wiz_focus_)];
                    pick_game(g);
                    wiz_existing_trophy_ = has_installed_trophy(g.name);
                }
                wizard_step_ = 2;
                age_ = 0.0f;
                feedback.play(hui::audio::Cue::select);
                return;
            }
            if (wiz_has_browse_row() && wiz_focus_ == items)
            {
                forwarder_.display_name.clear();
                advance_after_file_pick_ = true;
                feedback.play(hui::audio::Cue::open);
                if (current_target().library != GameLibrary::none)
                {
                    open_game_file(context);
                }
                else
                {
                    EditScreen *self = this;
                    context.push(make_file_picker_screen(
                        context, "/data", {},
                        [self](const std::string &path)
                        {
                            self->forwarder_.rom = rom_path_for(self->forwarder_.target, path);
                            if (self->forwarder_.display_name.empty())
                                self->forwarder_.display_name =
                                    name_from_rom(self->forwarder_.rom);
                            self->dirty_ = true;
                        }));
                }
                return;
            }
            // "Continue without a game"
            wiz_existing_trophy_ = false;
            wizard_step_ = 2;
            age_ = 0.0f;
            build(context);
            feedback.play(hui::audio::Cue::select);
            return;
        }
        toasts_.update(dt, feedback);
    }

    void draw_wizard_step1(Context &context, hui::ui::Canvas &scene,
                           hui::ui::Canvas &overlay) const
    {
        hui::gfx::DrawList &list = scene.list;
        const hui::ui::Fonts &fonts = context.fonts;
        const Color tint = accent();
        const Color kGold = Color::rgb(0xf5b942);
        const Color kCyan = Color::rgb(0x38bdf8);

        const Rect screen{0.0f, 0.0f, hui::gfx::kVirtualWidth, hui::gfx::kVirtualHeight};
        list.gradient_rect(screen, 0.0f, kInk.with_alpha(0.32f), kInk.with_alpha(0.90f));

        // Header
        hui::ui::text(list, fonts.semibold, "NEW TILE  \xC2\xB7  STEP 1 OF 2", kMargin, 78.0f,
                      19.0f, tint, hui::gfx::Align::left, 4.0f);
        hui::ui::text(list, fonts.display, "Pick a system & game", kMargin - 3.0f, 136.0f, 52.0f,
                      kWhite);

        // Target App horizontal tab strip with L1 / R1 glyphs
        const float strip_y = 162.0f;
        const float strip_h = 52.0f;
        hui::ui::draw_button(list, fonts, hui::ui::GlyphStyle::dark(), hui::ui::Button::l1,
                             kMargin, strip_y + strip_h * 0.5f, 30.0f);
        const float tabs_left = kMargin + 58.0f;
        const float tabs_right = hui::gfx::kVirtualWidth - kMargin - 58.0f;
        const float tabs_max_w = tabs_right - tabs_left;

        // Measure tabs to keep active tab centered/in-view
        std::vector<float> tab_w(targets_.size(), 0.0f);
        float total_w = 0.0f;
        float active_x0 = 0.0f;
        constexpr float kTabGap = 12.0f;
        for (std::size_t i = 0; i < targets_.size(); ++i)
        {
            const float tw = fonts.semibold.font->measure(targets_[i].name, 22.0f);
            const bool ra_ok = targets_[i].title_id[0] != '\0' &&
                               ra::supports_retroachievements(targets_[i].title_id);
            tab_w[i] = tw + (ra_ok ? 54.0f : 40.0f);
            if (static_cast<int>(i) == target_index_)
                active_x0 = total_w;
            total_w += tab_w[i] + kTabGap;
        }
        float tab_scroll = 0.0f;
        if (total_w > tabs_max_w && target_index_ >= 0 &&
            static_cast<std::size_t>(target_index_) < tab_w.size())
        {
            const float active_mid = active_x0 + tab_w[static_cast<std::size_t>(target_index_)] * 0.5f;
            tab_scroll = std::max(0.0f, std::min(total_w - tabs_max_w, active_mid - tabs_max_w * 0.5f));
        }

        float tx = tabs_left - tab_scroll;
        for (std::size_t i = 0; i < targets_.size(); ++i)
        {
            const float w = tab_w[i];
            if (tx + w >= tabs_left - 2.0f && tx <= tabs_right + 2.0f)
            {
                const bool active = static_cast<int>(i) == target_index_;
                const bool ra_ok = targets_[i].title_id[0] != '\0' &&
                                   ra::supports_retroachievements(targets_[i].title_id);
                const Rect pill{tx, strip_y, w, strip_h};
                if (active)
                {
                    list.glow(pill, 26.0f, 16.0f, tint.with_alpha(0.32f));
                    list.rounded_rect(pill, 26.0f, kWhite);
                }
                else
                {
                    list.rounded_rect(pill, 26.0f, kWhite.with_alpha(0.08f));
                    list.bordered_rect(pill, 26.0f, Color::rgb(0x000000, 0.0f), 1.0f,
                                       kWhite.with_alpha(0.14f));
                }
                const float label_x = pill.x + 20.0f;
                hui::ui::text(list, active ? fonts.semibold : fonts.regular, targets_[i].name,
                              label_x, pill.cy() + 8.0f, 22.0f,
                              active ? kInk : kWhite.with_alpha(0.76f));
                if (ra_ok)
                {
                    // Small gold indicator dot for RA-capable systems
                    const Rect dot{pill.x + pill.w - 22.0f, pill.cy() - 4.5f, 9.0f, 9.0f};
                    list.rounded_rect(dot, 4.5f, active ? Color::rgb(0xd97706) : kGold);
                }
            }
            tx += w + kTabGap;
        }
        hui::ui::draw_button(list, fonts, hui::ui::GlyphStyle::dark(), hui::ui::Button::r1,
                             hui::gfx::kVirtualWidth - kMargin - 42.0f, strip_y + strip_h * 0.5f,
                             30.0f);

        // Target info bar + RA Trophies badge
        const float info_y = 256.0f;
        const int items = wiz_item_count();
        char summary[160];
        if (current_target().stream)
            std::snprintf(summary, sizeof(summary), "%s  \xC2\xB7  %d streaming app%s",
                          current_target().name, items, items == 1 ? "" : "s");
        else if (current_target().library != GameLibrary::none)
            std::snprintf(summary, sizeof(summary), "%s  \xC2\xB7  %d game%s found",
                          current_target().name, items, items == 1 ? "" : "s");
        else
            std::snprintf(summary, sizeof(summary), "%s  \xC2\xB7  Browse any ROM or app",
                          current_target().name);
        const float sw = hui::ui::text(list, fonts.regular, summary, kMargin, info_y, 24.0f,
                                       kWhite.with_alpha(0.76f));
        if (ra::supports_retroachievements(forwarder_.target))
        {
            const std::string badge = "RA TROPHIES SUPPORTED";
            const float bw = fonts.semibold.font->measure(badge, 16.0f) + 28.0f;
            const Rect pill{kMargin + sw + 22.0f, info_y - 24.0f, bw, 32.0f};
            list.rounded_rect(pill, 16.0f, kGold.with_alpha(0.18f));
            list.bordered_rect(pill, 16.0f, Color::rgb(0x000000, 0.0f), 1.5f,
                               kGold.with_alpha(0.65f));
            hui::ui::text(list, fonts.semibold, badge, pill.cx(), pill.cy() + 5.5f, 16.0f, kGold,
                          hui::gfx::Align::center, 1.5f);
        }

        // Frosted Game List Sheet
        const Rect sheet{kMargin, 286.0f, hui::gfx::kVirtualWidth - kMargin * 2.0f, 676.0f};
        hui::gfx::DrawList &ol = overlay.list;
        ol.shadow({sheet.x, sheet.y + 18.0f, sheet.w, sheet.h}, 34.0f, 52.0f,
                  Color::rgb(0x000000, 0.50f));
        if (overlay.glass != 0)
            ol.glass(overlay.glass, sheet, 34.0f, kWhite);
        ol.rounded_rect(sheet, 34.0f, Color::rgb(0x101422, 0.72f));
        ol.bordered_rect(sheet, 34.0f, Color::rgb(0x000000, 0.0f), 1.5f,
                         kWhite.with_alpha(0.18f));

        constexpr int kVisibleRows = 8;
        const int total_rows = wiz_row_count();
        const float pad_x = 28.0f;
        const float pad_y = 22.0f;
        const float row_h = 74.0f;
        const float row_gap = 6.0f;
        const float row_w = sheet.w - pad_x * 2.0f - (total_rows > kVisibleRows ? 20.0f : 0.0f);

        for (int vis = 0; vis < kVisibleRows; ++vis)
        {
            const int idx = wiz_scroll_ + vis;
            if (idx >= total_rows)
                break;
            const Rect r{sheet.x + pad_x,
                         sheet.y + pad_y + static_cast<float>(vis) * (row_h + row_gap), row_w,
                         row_h};
            const bool focused = idx == wiz_focus_;
            if (focused)
            {
                ol.rounded_rect(r, 18.0f, kWhite.with_alpha(0.13f));
                ol.bordered_rect(r, 18.0f, Color::rgb(0x000000, 0.0f), 2.0f,
                                 tint.with_alpha(0.9f));
            }
            else
            {
                ol.rounded_rect(r, 18.0f, kWhite.with_alpha(0.03f));
            }

            if (idx < items)
            {
                std::string title;
                std::string subtitle;
                bool exists = false;
                bool has_trp = false;
                if (current_target().stream)
                {
                    title = wiz_stream_apps_[static_cast<std::size_t>(idx)].name;
                    subtitle = "Streaming app";
                }
                else
                {
                    const LibraryGame &g = games_[static_cast<std::size_t>(idx)];
                    title = g.name;
                    subtitle = g.kind;
                    exists = has_existing_tile(g.path);
                    has_trp = has_installed_trophy(g.name);
                }

                // Right-aligned status pills
                float right_x = r.x + r.w - 22.0f;
                auto draw_pill = [&](const std::string &lbl, const Color &col)
                {
                    const float pw = fonts.semibold.font->measure(lbl, 16.0f) + 24.0f;
                    const Rect pr{right_x - pw, r.cy() - 15.0f, pw, 30.0f};
                    ol.rounded_rect(pr, 15.0f, col.with_alpha(0.18f));
                    ol.bordered_rect(pr, 15.0f, Color::rgb(0x000000, 0.0f), 1.0f,
                                     col.with_alpha(0.55f));
                    hui::ui::text(ol, fonts.semibold, lbl, pr.cx(), pr.cy() + 5.5f, 16.0f, col,
                                  hui::gfx::Align::center);
                    right_x -= pw + 10.0f;
                };
                if (exists)
                    draw_pill("Tile exists", kCyan);
                if (has_trp)
                    draw_pill("Trophies installed", kGold);

                const float max_title_w = std::max(220.0f, right_x - (r.x + 28.0f) - 16.0f);
                const float text_y = subtitle.empty() ? (r.cy() + 9.0f) : (r.y + 34.0f);
                hui::ui::text(ol, focused ? fonts.semibold : fonts.regular,
                              fonts.semibold.font->fit(title, 26.0f, max_title_w), r.x + 26.0f,
                              text_y, 26.0f, focused ? kWhite : kWhite.with_alpha(0.84f));
                if (!subtitle.empty())
                {
                    hui::ui::text(ol, fonts.regular,
                                  fonts.regular.font->fit(subtitle, 18.0f, max_title_w),
                                  r.x + 26.0f, r.y + 60.0f, 18.0f, kWhite.with_alpha(0.48f));
                }
            }
            else if (wiz_has_browse_row() && idx == items)
            {
                hui::ui::text(ol, fonts.semibold, "+  Browse ROM file manually...", r.x + 26.0f,
                              r.cy() + 8.0f, 24.0f, focused ? kWhite : tint.with_alpha(0.92f));
            }
            else
            {
                hui::ui::text(ol, fonts.regular, "+  Continue without a game", r.x + 26.0f,
                              r.cy() + 8.0f, 24.0f,
                              focused ? kWhite : kWhite.with_alpha(0.66f));
            }
        }

        // Scrollbar when more than 8 rows
        if (total_rows > kVisibleRows)
        {
            const float track_x = sheet.x + sheet.w - 18.0f;
            const float track_y = sheet.y + pad_y;
            const float track_h = sheet.h - pad_y * 2.0f;
            ol.rounded_rect({track_x, track_y, 6.0f, track_h}, 3.0f, kWhite.with_alpha(0.10f));
            const float frac = static_cast<float>(kVisibleRows) / static_cast<float>(total_rows);
            const float thumb_h = std::max(36.0f, track_h * frac);
            const float pos =
                static_cast<float>(wiz_scroll_) / static_cast<float>(total_rows - kVisibleRows);
            ol.rounded_rect({track_x, track_y + (track_h - thumb_h) * pos, 6.0f, thumb_h}, 3.0f,
                            tint.with_alpha(0.85f));
        }

        else if (autofilling_)
        {
            std::string status;
            {
                std::lock_guard<std::mutex> lock(autofill_mutex_);
                status = autofill_status_;
            }
            if (status.empty())
                status = "Fetching art from SteamGridDB...";
            draw_busy_overlay(context, overlay, "Auto-filling art...", status);
        }
        toasts_.draw(overlay);
    }

    // ---- drawing --------------------------------------------------------------

    float stagger(int index, float step, float duration) const
    {
        return hui::tween::stagger(age_, index, step, duration);
    }

    Color accent() const
    {
        return accent_for(forwarder_.title_id.empty() ? std::string("__new__")
                                                      : forwarder_.title_id);
    }

    bool draw(Context &context, hui::ui::Canvas &scene, hui::ui::Canvas &overlay) const override
    {
        if (wizard_step_ == 1)
        {
            draw_wizard_step1(context, scene, overlay);
            return true;
        }
        draw_background(scene.list);
        draw_hero(context, scene.list);
        // The sheet sits in the overlay so Frame::glass can blur the hero and
        // background behind it, as the concept's details sheet does.
        draw_sheet(context, overlay);
        form_.draw(overlay);
        dialog_.draw(overlay);
        prompt_.draw(overlay);
        if (deleting_)
        {
            const std::string name =
                forwarder_.display_name.empty() ? forwarder_.title_id : forwarder_.display_name;
            draw_busy_overlay(context, overlay, "Deleting " + name + "...",
                              "Removing tile from PS5 Home Screen...");
        }
        else if (ra_syncing_)
        {
            std::string status;
            {
                std::lock_guard<std::mutex> lock(ra_mutex_);
                status = ra_status_;
            }
            if (status.empty())
                status = "Syncing RetroAchievements...";
            draw_busy_overlay(context, overlay, "Generating PS5 Trophies...", status);
        }
        else if (autofilling_)
        {
            std::string status;
            {
                std::lock_guard<std::mutex> lock(autofill_mutex_);
                status = autofill_status_;
            }
            if (status.empty())
                status = "Fetching art from SteamGridDB...";
            draw_busy_overlay(context, overlay, "Auto-filling art...", status);
        }
        toasts_.draw(overlay);
        return true;
    }

    void draw_busy_overlay(Context &context, hui::ui::Canvas &overlay, const std::string &heading,
                           const std::string &detail) const
    {
        hui::gfx::DrawList &list = overlay.list;
        const hui::ui::Fonts &fonts = context.fonts;
        const Rect screen{0.0f, 0.0f, hui::gfx::kVirtualWidth, hui::gfx::kVirtualHeight};
        list.rounded_rect(screen, 0.0f, Color::rgb(0x05070e, 0.65f));

        const Rect card{(hui::gfx::kVirtualWidth - 680.0f) * 0.5f,
                        (hui::gfx::kVirtualHeight - 260.0f) * 0.5f, 680.0f, 260.0f};
        list.shadow({card.x, card.y + 18.0f, card.w, card.h}, 32.0f, 48.0f,
                    Color::rgb(0x000000, 0.55f));
        if (overlay.glass != 0)
            list.glass(overlay.glass, card, 32.0f, kWhite);
        list.rounded_rect(card, 32.0f, Color::rgb(0x111524, 0.84f));
        list.bordered_rect(card, 32.0f, Color::rgb(0x000000, 0.0f), 1.5f,
                           kWhite.with_alpha(0.20f));

        const float cx = card.cx();
        const float cy = card.y + 82.0f;
        const float radius = 32.0f;
        const float thickness = 6.0f;
        list.ring(cx, cy, radius, thickness, kWhite.with_alpha(0.16f));
        const float start = context.settings.reduced_motion ? 0.0f : clock_ * 5.2f;
        const float sweep = context.settings.reduced_motion
                                ? 2.1f
                                : (1.85f + 0.55f * std::sin(clock_ * 2.6f));
        list.arc(cx, cy, radius, thickness, start, sweep, accent(), true);

        hui::ui::text(list, fonts.semibold,
                      fonts.semibold.font->fit(heading, 28.0f, card.w - 64.0f), cx,
                      card.y + 168.0f, 28.0f, kWhite, hui::gfx::Align::center);
        hui::ui::text(list, fonts.regular,
                      fonts.regular.font->fit(detail, 21.0f, card.w - 64.0f), cx, card.y + 210.0f,
                      21.0f, kWhite.with_alpha(0.68f), hui::gfx::Align::center);
    }

    // The forwarder's own background under everything, darkened toward the
    // bottom so the hero text and the sheet read; without one the aurora
    // backdrop shows through as on the home screen.
    void draw_background(hui::gfx::DrawList &list) const
    {
        const Rect screen{0.0f, 0.0f, hui::gfx::kVirtualWidth, hui::gfx::kVirtualHeight};
        if (background_tex_ != 0)
        {
            const float in = stagger(0, 0.0f, 0.8f);
            list.image(background_tex_, screen, hui::gfx::kFullUv, kWhite.with_alpha(in), 0.0f);
        }
        list.gradient_rect(screen, 0.0f, kInk.with_alpha(background_tex_ != 0 ? 0.25f : 0.0f),
                           kInk.with_alpha(0.9f));
    }

    // Compact hero header (~22% height) so the split card below can show 8-9 rows
    // at once without scrolling, while still showcasing the icon, title, tagline,
    // and completeness bar.
    void draw_hero(Context &context, hui::gfx::DrawList &list) const
    {
        const hui::ui::Fonts &fonts = context.fonts;
        const float in = stagger(1, 0.08f, 0.6f);
        const float slide = 24.0f * (1.0f - in);
        const Color tint = accent();
        char text[160];
        list.push_opacity(in);

        const float bob = context.settings.reduced_motion ? 0.0f : std::sin(clock_ * 0.8f) * 4.0f;
        const Rect art{1608.0f + slide * 1.4f, 62.0f + bob, 216.0f, 216.0f};
        list.glow(art.inset(20.0f), 42.0f, 64.0f, tint.with_alpha(0.3f));
        list.shadow({art.x, art.y + 18.0f, art.w, art.h}, 28.0f, 36.0f,
                    Color::rgb(0x000000, 0.55f));
        if (icon_tex_ != 0)
        {
            list.image(icon_tex_, art, hui::gfx::kFullUv, kWhite, 28.0f);
        }
        else
        {
            list.gradient_rect(art, 28.0f, hui::gfx::mix(tint, kInk, 0.4f), kInk);
            hui::ui::text(list, fonts.regular, "no icon yet", art.cx(), art.cy() + 6.0f, 22.0f,
                          kWhite.with_alpha(0.6f), hui::gfx::Align::center);
        }
        list.bordered_rect(art, 28.0f, Color::rgb(0x000000, 0.0f), 2.0f, kWhite.with_alpha(0.16f));

        const float x = kMargin + slide;
        hui::ui::text(list, fonts.semibold,
                      editing_ ? "EDIT TILE" : "NEW TILE  \xC2\xB7  STEP 2 OF 2", x, 86.0f, 18.0f,
                      tint, hui::gfx::Align::left, 4.0f);
        const bool untitled = forwarder_.display_name.empty();
        const std::string title =
            untitled ? std::string("Untitled tile") : forwarder_.display_name;
        hui::ui::text(list, fonts.display, fonts.display.font->fit(title, 64.0f, 1460.0f), x - 3.0f,
                      150.0f, 64.0f, untitled ? kWhite.with_alpha(0.45f) : kWhite);

        const bool stream = is_stream_target(forwarder_.target);
        const bool game = library_of(forwarder_.target) != GameLibrary::none;
        const std::string rom =
            stream ? (forwarder_.app.empty() ? std::string("no app") : forwarder_.app)
            : forwarder_.rom.empty() ? std::string(game ? "no game" : "no ROM")
            : game                   ? library_game_name(forwarder_.target, forwarder_.rom)
                                     : forwarder_.rom;
        (void)std::snprintf(text, sizeof(text), "%s  \xC2\xB7  %s  \xC2\xB7  %s",
                            target_display_name(forwarder_.target).c_str(),
                            forwarder_.title_id.c_str(), rom.c_str());
        hui::ui::text(list, fonts.regular, fonts.regular.font->fit(text, 23.0f, 1460.0f), x, 190.0f,
                      23.0f, kWhite.with_alpha(0.78f));

        // Show the tile's actual Home Screen tagline if set.
        if (!forwarder_.description.empty())
        {
            hui::ui::text(list, fonts.regular,
                          fonts.regular.font->fit(forwarder_.description, 22.0f, 1460.0f), x,
                          226.0f, 22.0f, kWhite.with_alpha(0.90f));
        }

        const int parts = 7;
        const int done = (forwarder_.display_name.empty() ? 0 : 1) +
                         (forwarder_.target.empty() ? 0 : 1) + (has_icon() ? 1 : 0) +
                         (has_background() ? 1 : 0) + (has_logo() ? 1 : 0) +
                         (!forwarder_.description.empty() ? 1 : 0) + (has_music() ? 1 : 0);
        const float progress = static_cast<float>(done) / static_cast<float>(parts);
        const Rect bar{x, 260.0f, 380.0f, 8.0f};
        list.rounded_rect(bar, 4.0f, kWhite.with_alpha(0.18f));
        if (done > 0)
            list.rounded_rect({bar.x, bar.y, std::max(8.0f, bar.w * progress * in), bar.h}, 4.0f,
                              tint);
        const bool ready =
            !forwarder_.display_name.empty() && !forwarder_.target.empty() && has_icon();
        (void)std::snprintf(text, sizeof(text), "%d of %d set  \xC2\xB7  %s", done, parts,
                            ready ? (editing_ ? "ready to save" : "ready to create")
                                  : "name, target and icon are required");
        hui::ui::text(list, fonts.regular, text, bar.x + bar.w + 22.0f, 272.0f, 20.0f,
                      kWhite.with_alpha(0.7f));
        list.pop_opacity();
    }

    // The concept's frosted details sheet, with the form where its artwork
    // and blurb go and its three stat tiles reporting the presentation assets.
    void draw_sheet(Context &context, hui::ui::Canvas &overlay) const
    {
        hui::gfx::DrawList &list = overlay.list;
        const hui::ui::Fonts &fonts = context.fonts;
        const Color tint = accent();
        const float t = stagger(2, 0.1f, 0.5f);
        const Rect sheet{kSheet.x, kSheet.y + 60.0f * (1.0f - t), kSheet.w, kSheet.h};
        list.push_opacity(hui::tween::clamp01(t * 1.4f));
        list.shadow({sheet.x, sheet.y + 20.0f, sheet.w, sheet.h}, 44.0f, 60.0f,
                    Color::rgb(0x000000, 0.5f));
        if (overlay.glass != 0)
            list.glass(overlay.glass, sheet, 44.0f, kWhite);
        list.rounded_rect(
            sheet, 44.0f,
            hui::gfx::mix(hui::gfx::mix(tint, kInk, 0.75f), kInk, 0.5f).with_alpha(0.62f));
        list.bordered_rect(sheet, 44.0f, Color::rgb(0x000000, 0.0f), 1.5f,
                           kWhite.with_alpha(0.22f));

        // Stat tiles on the right: Row 1 (ICON / BACKGROUND / MUSIC) + Row 2 (HOME LOGO / DESCRIPTION).
        const float tiles_total_w = kTilePitch * 2.0f + kTileW;
        const float tiles_x = sheet.x + sheet.w - 44.0f - tiles_total_w;
        const float tiles_y = sheet.y + 44.0f;
        const char *labels[3] = {"ICON", "BACKGROUND", "MUSIC"};
        for (int i = 0; i < 3; ++i)
        {
            const float appear = hui::tween::stagger(age_, 3 + i, 0.10f, 0.55f);
            const Rect tile{tiles_x + static_cast<float>(i) * kTilePitch,
                            tiles_y + 20.0f * (1.0f - appear), kTileW, kTileH};
            list.push_opacity(appear);
            list.rounded_rect(tile, 20.0f, kWhite.with_alpha(0.08f));
            hui::ui::text(list, fonts.semibold, labels[i], tile.x + 20.0f, tile.y + 34.0f, 15.0f,
                          kWhite.with_alpha(0.55f), hui::gfx::Align::left, 3.0f);
            const char *value = "Missing";
            Color value_color = kWhite.with_alpha(0.5f);
            if (i == 0 && has_icon())
            {
                value = "Set";
                value_color = kWhite;
                if (icon_tex_ != 0)
                    list.image(icon_tex_,
                               {tile.x + tile.w - 20.0f - 54.0f, tile.y + 44.0f, 54.0f, 54.0f},
                               hui::gfx::kFullUv, kWhite, 12.0f);
            }
            else if (i == 1)
            {
                value = has_background() ? "Set" : "None";
                value_color = has_background() ? kWhite : kWhite.with_alpha(0.5f);
            }
            else if (i == 2)
            {
                const bool playing = context.music != nullptr && context.music->playing();
                value = playing ? "Playing" : (has_music() ? "Set" : "None");
                value_color = has_music() ? (playing ? tint : kWhite) : kWhite.with_alpha(0.5f);
                if (playing)
                {
                    const float level = 0.5f + 0.5f * hui::ui::breathe(clock_, 1.1f);
                    for (int b = 0; b < 4; ++b)
                    {
                        const float h =
                            10.0f +
                            22.0f * level * (0.55f + 0.45f * std::sin(clock_ * 5.0f + b * 1.7f));
                        list.rounded_rect({tile.x + tile.w - 20.0f - 44.0f + b * 11.0f,
                                           tile.y + 92.0f - h, 7.0f, h},
                                          3.0f, tint.with_alpha(0.9f));
                    }
                }
            }
            hui::ui::text(list, fonts.semibold, value, tile.x + 20.0f, tile.y + 88.0f, 32.0f,
                          value_color);
            list.pop_opacity();
        }

        // Row 2: HOME LOGO and DESCRIPTION cards
        const float row2_y = tiles_y + kTileH + 18.0f;
        const float half_gap = 18.0f;
        const float half_w = (tiles_total_w - half_gap) * 0.5f;
        const Rect logo_tile{tiles_x, row2_y, half_w, 108.0f};
        list.rounded_rect(logo_tile, 20.0f, kWhite.with_alpha(0.08f));
        hui::ui::text(list, fonts.semibold, "HOME LOGO", logo_tile.x + 20.0f, logo_tile.y + 34.0f,
                      15.0f, kWhite.with_alpha(0.55f), hui::gfx::Align::left, 3.0f);
        hui::ui::text(list, fonts.semibold, has_logo() ? "Set" : "None", logo_tile.x + 20.0f,
                      logo_tile.y + 84.0f, 30.0f, has_logo() ? kWhite : kWhite.with_alpha(0.5f));

        const Rect desc_tile{tiles_x + half_w + half_gap, row2_y, half_w, 108.0f};
        list.rounded_rect(desc_tile, 20.0f, kWhite.with_alpha(0.08f));
        hui::ui::text(list, fonts.semibold, "DESCRIPTION", desc_tile.x + 20.0f, desc_tile.y + 34.0f,
                      15.0f, kWhite.with_alpha(0.55f), hui::gfx::Align::left, 3.0f);
        if (!forwarder_.description.empty())
        {
            hui::ui::paragraph(list, fonts.regular, forwarder_.description, desc_tile.x + 20.0f,
                               desc_tile.y + 62.0f, 18.0f, desc_tile.w - 40.0f, 24.0f,
                               kWhite.with_alpha(0.88f), 2);
        }
        else
        {
            hui::ui::text(list, fonts.semibold, "None", desc_tile.x + 20.0f, desc_tile.y + 84.0f,
                          30.0f, kWhite.with_alpha(0.5f));
        }

        // Highlight PS5 Trophy support right below Row 2 when supported.
        float helper_y = row2_y + 108.0f + 34.0f;
        if (ra::supports_retroachievements(forwarder_.target))
        {
            const Color kGold = Color::rgb(0xf5b942);
            const Rect tbar{tiles_x, row2_y + 108.0f + 18.0f, tiles_total_w, 58.0f};
            list.rounded_rect(tbar, 18.0f, kGold.with_alpha(0.13f));
            list.bordered_rect(tbar, 18.0f, Color::rgb(0x000000, 0.0f), 1.5f,
                               kGold.with_alpha(0.45f));
            std::string tmsg = "Supported  \xC2\xB7  Toggle Generate PS5 trophies";
            if (ra_syncing_)
            {
                tmsg = "Syncing with RetroAchievements...";
            }
            else if (editing_)
            {
                ra::TileTrophyState st;
                if (ra::load_tile_state(
                        context.settings.forwarders_root + "/" + forwarder_.title_id, st))
                {
                    tmsg = "Synced  \xC2\xB7  " + std::to_string(st.unlocked_count) + " / " +
                           std::to_string(st.trophy_count) + " unlocked";
                }
                else
                {
                    tmsg = "Supported  \xC2\xB7  Select PS5 Trophies to generate";
                }
            }
            else if (wiz_existing_trophy_)
            {
                tmsg = "Existing trophy set found (will auto-attach)";
            }
            else if (ra_create_trophies_)
            {
                tmsg = "Will generate from RetroAchievements on create";
            }
            hui::ui::text(list, fonts.semibold, "TROPHIES", tbar.x + 20.0f, tbar.cy() + 6.0f,
                          15.0f, kGold, hui::gfx::Align::left, 2.5f);
            hui::ui::text(list, fonts.regular,
                          fonts.regular.font->fit(tmsg, 20.0f, tbar.w - 150.0f), tbar.x + 132.0f,
                          tbar.cy() + 7.0f, 20.0f, kWhite.with_alpha(0.90f));
            helper_y = tbar.y + tbar.h + 34.0f;
        }

        // Under the tiles: where the row controls lead.
        std::string helper_text =
            "Pick the icon from a file or SteamGridDB; backgrounds and music are optional and "
            "previewed here.";
        if (converting_)
            helper_text = "Converting audio to ATRAC9...";
        else if (ra_syncing_)
        {
            std::lock_guard<std::mutex> lock(ra_mutex_);
            helper_text = ra_status_.empty() ? "Syncing RetroAchievements to PS5 Trophies..."
                                             : ra_status_;
        }
        hui::ui::paragraph(list, fonts.regular, helper_text, tiles_x, helper_y, 22.0f,
                           tiles_total_w, 30.0f, kWhite.with_alpha(0.6f), 3);
        list.pop_opacity();
    }

    std::span<const hui::ui::Hint> hints() const override
    {
        static const hui::ui::Hint kStep1[] = {
            {hui::ui::Button::l1, "System"},
            {hui::ui::Button::r1, "System"},
            {hui::ui::Button::cross, "Select"},
            {hui::ui::Button::circle, "Back"},
        };
        static const hui::ui::Hint kEdit[] = {
            {hui::ui::Button::cross, "Select"},
            {hui::ui::Button::square, "Auto-fill art"},
            {hui::ui::Button::triangle, "Save"},
            {hui::ui::Button::circle, "Back"},
        };
        static const hui::ui::Hint kNew[] = {
            {hui::ui::Button::cross, "Select"},
            {hui::ui::Button::square, "Auto-fill art"},
            {hui::ui::Button::triangle, "Create tile"},
            {hui::ui::Button::circle, "Change game"},
        };
        if (wizard_step_ == 1)
            return std::span<const hui::ui::Hint>(kStep1);
        return editing_ ? std::span<const hui::ui::Hint>(kEdit)
                        : std::span<const hui::ui::Hint>(kNew);
    }

  private:
    Context *context_;
    Forwarder forwarder_;
    Assets assets_;
    bool editing_;
    int wizard_step_ = 2; // 1 = Pick System & Game (new tile only), 2 = Customize & Create
    std::vector<Forwarder> existing_tiles_;
    std::vector<std::string> installed_trophy_titles_;
    std::vector<StreamApp> wiz_stream_apps_;
    int wiz_focus_ = 0;
    int wiz_scroll_ = 0;
    bool wiz_existing_trophy_ = false;
    bool advance_after_file_pick_ = false;
    std::vector<Target> targets_;
    int target_index_ = 0;
    bool dirty_ = false;
    Prompting prompting_ = Prompting::none;
    DialogKind dialog_kind_ = DialogKind::none;
    mutable hui::ui::Form form_;
    mutable hui::ui::Dialog dialog_;
    mutable hui::ui::InputPrompt prompt_;
    mutable hui::ui::ToastStack toasts_;
    float age_ = 0.0f;   // seconds since the screen opened (entrance stagger)
    float clock_ = 0.0f; // free-running, for the artwork's float and the meter

    // Live preview.
    std::uint32_t icon_tex_ = 0;
    std::uint32_t background_tex_ = 0;
    bool icon_dirty_ = false;       // a new icon was picked
    bool media_changed_ = false;    // icon, background, or music changed during this edit session
    bool logo_changed_ = false;     // logo.png changed during this edit session
    bool icon_from_poster_ = false; // the icon is the picked app's box art, not the player's choice
    // What the streaming target's client published (fwd/stream_catalog.hpp).
    std::vector<StreamPc> catalog_;
    int pc_index_ = 0; // into catalog_; one past it: pc_custom_value_
    bool pc_custom_ = false;
    std::string pc_custom_value_;
    bool type_app_ = false; // open the app name prompt on the next frame
    // The emulator's games, while its list is open (fwd/x360_library.hpp).
    std::string x360_install_;
    std::vector<LibraryGame> games_;
    std::vector<RetroArchCore> cores_;
    std::vector<std::string> badges_;
    bool choose_game_file_ = false; // open the file picker on the next frame
    bool background_dirty_ = false; // a new background was picked
    bool music_dirty_ = false;      // new music was picked or converted
    bool existing_loaded_ = false;  // an existing forwarder's files were read

    // Online AT9 conversion worker.
    bool converting_ = false;
    bool convert_running_ = false;
    std::atomic<bool> convert_done_{false};
    pthread_t convert_thread_{};
    std::mutex convert_mutex_;
    std::vector<unsigned char> convert_in_;
    std::vector<unsigned char> convert_out_;
    std::string convert_name_;
    std::string convert_error_;

    // Forwarder deletion worker.
    bool deleting_ = false;
    bool delete_running_ = false;
    std::atomic<bool> delete_done_{false};
    bool delete_ok_ = false;
    pthread_t delete_thread_{};
    std::string delete_root_;
    std::string delete_title_id_;

    // RetroAchievements PS5 Trophy2 sync worker.
    bool ra_create_trophies_ = false;
    bool ra_pop_after_sync_ = false;
    bool ra_start_pending_ = false;
    bool ra_prompt_pending_ = false;
    std::vector<ra::GameCandidate> ra_candidates_;
    std::uint32_t ra_override_id_ = 0;
    bool ra_syncing_ = false;
    bool ra_running_ = false;
    std::atomic<bool> ra_done_{false};
    pthread_t ra_thread_{};
    mutable std::mutex ra_mutex_;
    Forwarder ra_req_forwarder_;
    std::string ra_req_root_;
    Settings ra_req_settings_;
    std::uint32_t ra_req_game_id_ = 0;
    std::string ra_status_;
    ra::SyncResult ra_result_;

    // 1-click Auto-Fill Art worker.
    bool autofilling_ = false;
    bool autofill_running_ = false;
    std::atomic<bool> autofill_done_{false};
    pthread_t autofill_thread_{};
    mutable std::mutex autofill_mutex_;
    std::string autofill_key_;
    std::string autofill_query_;
    std::string autofill_status_;
    std::string autofill_game_name_;
    std::string autofill_error_;
    std::vector<unsigned char> autofill_icon_;
    std::vector<unsigned char> autofill_dds_;
    std::vector<unsigned char> autofill_logo_;
    std::string autofill_desc_;
};

} // namespace

std::unique_ptr<Screen> make_edit_screen(Context &context, Forwarder initial, bool editing)
{
    return std::make_unique<EditScreen>(context, std::move(initial), editing);
}

} // namespace fwd
