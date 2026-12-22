// ps5fwdgen - Settings: where forwarders live, input/sound options, and manual Sync All trophies.
// Copyright (C) 2026 heydemoura
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The SteamGridDB key is injected at build time from an environment value
// (a GitHub secret in CI), so it is not editable here. The theme is fixed to
// match the home screen's design language, so there is no theme option.
// RetroAchievements settings live in the standalone ps5-retro-trophies payload
// (/data/ps5-retro-trophies/settings.ini & its web dashboard).

#include "app/screens/settings_screen.hpp"

#include "app/context.hpp"
#include "app/keyboard_prompt.hpp"
#include "app/tile.hpp"
#include "platform/launcher_inject.hpp"
#include "ra/retroachievements.hpp"
#include "ui/components/form.hpp"
#include "ui/components/input_prompt.hpp"
#include "ui/components/toast.hpp"
#include "ui/fonts.hpp"

#include <atomic>
#include <cmath>
#include <memory>
#include <mutex>
#include <pthread.h>
#include <span>
#include <string>

namespace fwd
{

namespace
{

enum Row
{
    RowRoot = 1,
    RowDirectLaunch,
    RowIconBadge,
    RowSwap,
    RowSounds,
    RowMotion,
    RowSyncAll,
};

constexpr hui::gfx::Rect kFormBounds{96.0f, 270.0f, 1200.0f, 680.0f};

class SettingsScreen final : public Screen
{
  public:
    explicit SettingsScreen(Context &context)
    {
        restyle(context);
        form_.set_bounds(kFormBounds);
        form_.set_active(true);
        bind_keyboard_prompt(prompt_); // R2 confirms
        prompt_.style.buttons = false; // single Done
        build(context);
    }

    ~SettingsScreen() override
    {
        join_sync_all();
    }

    void restyle(Context &context) override
    {
        form_.style.theme = context.theme;
        form_.style.panel = true;
        style_keyboard_prompt(prompt_, context.theme);
        toasts_.style.theme = context.theme;
    }

    void build(Context &context)
    {
        const int keep = form_.focus_id();
        form_.clear();
        form_.add_header("Storage");
        form_.add_action(RowRoot, "Tiles folder").text = context.settings.forwarders_root;
        form_.add_toggle(RowDirectLaunch, "Direct launch (native play time)",
                         context.settings.direct_launch);
        form_.add_toggle(RowIconBadge, "Platform badge on icon", context.settings.icon_badge);
        form_.add_header("Input & sound");
        form_.add_toggle(RowSwap, "Circle confirms (swap X/O)", context.settings.swap_confirm);
        form_.add_toggle(RowSounds, "Interface sounds", context.settings.sounds);
        form_.add_toggle(RowMotion, "Reduced motion", context.settings.reduced_motion);
        form_.add_header("PS5 Trophies");
        form_.add_action(RowSyncAll, "Sync all PS5 trophies").text =
            syncing_all_ ? "Syncing..." : "Run now";
        if (keep != 0)
            form_.focus_row(keep, true);
    }

    void backdrop(Context &context, hui::gfx::BackdropSpec &spec) const override
    {
        (void)context;
        spec = app_backdrop();
    }

    void update(Context &context, const hui::InputFrame &input, float dt,
                hui::ui::Feedback &feedback) override
    {
        clock_ += dt;
        poll_sync_all(context, feedback);
        if (syncing_all_)
        {
            toasts_.update(dt, feedback);
            return;
        }
        if (prompt_.is_open())
        {
            const hui::ui::Event event = prompt_.handle(input, feedback);
            if (event == hui::ui::Event::activated)
            {
                if (!prompt_.text().empty())
                    context.settings.forwarders_root = prompt_.text();
                context.save_settings();
                build(context);
            }
            prompt_.update(dt);
            toasts_.update(dt, feedback);
            return;
        }
        prompt_.update(dt);
        if (input.is_pressed(hui::Action::back))
        {
            context.save_settings();
            context.pop();
            return;
        }
        const hui::ui::Event event = form_.handle(input, feedback);
        if (event == hui::ui::Event::changed)
        {
            switch (form_.changed_id())
            {
            case RowDirectLaunch:
                context.settings.direct_launch = form_.toggle_value(RowDirectLaunch);
                break;
            case RowIconBadge:
                context.settings.icon_badge = form_.toggle_value(RowIconBadge);
                break;
            case RowSwap:
                context.settings.swap_confirm = form_.toggle_value(RowSwap);
                context.settings_changed = true;
                break;
            case RowSounds:
                context.settings.sounds = form_.toggle_value(RowSounds);
                break;
            case RowMotion:
                context.settings.reduced_motion = form_.toggle_value(RowMotion);
                break;
            default:
                break;
            }
            context.save_settings();
        }
        else if (event == hui::ui::Event::activated)
        {
            if (form_.focus_id() == RowRoot)
            {
                prompt_.set_title("Tiles folder (/data/homebrew)");
                prompt_.style.max_length = 120;
                prompt_.open(feedback, context.settings.forwarders_root);
            }
            else if (form_.focus_id() == RowSyncAll)
            {
                start_sync_all(context);
            }
        }
        form_.update(dt);
        toasts_.update(dt, feedback);
    }

    bool dev_inject_text(Context &context, const std::string &text) override
    {
        if (!prompt_.is_open())
            return false;
        if (!text.empty())
            context.settings.forwarders_root = text;
        context.save_settings();
        prompt_.dismiss();
        build(context);
        return true;
    }

    bool draw(Context &context, hui::ui::Canvas &scene, hui::ui::Canvas &overlay) const override
    {
        const hui::gfx::Color white = hui::gfx::Color::rgb(0xffffff);
        hui::ui::text(scene.list, context.fonts.display, "Settings", 96.0f, 150.0f, 46.0f, white);
        hui::ui::text(scene.list, context.fonts.regular,
                      "SteamGridDB uses a key built into the app.", 96.0f, 206.0f, 24.0f,
                      white.with_alpha(0.55f));
        const launcher::State state = launcher::state();
        const bool bad = state == launcher::State::no_elfldr || state == launcher::State::failed;
        hui::ui::text(scene.list, context.fonts.regular, launcher::describe(state), 1824.0f, 206.0f,
                      24.0f, bad ? context.theme.warning : white.with_alpha(0.55f),
                      hui::gfx::Align::right);
        form_.draw(scene);
        if (!context.version.empty())
            hui::ui::text(scene.list, context.fonts.regular, "Version " + context.version, 96.0f,
                          1010.0f, 22.0f, white.with_alpha(0.45f));
        const bool modal = prompt_.visible() || syncing_all_;
        if (syncing_all_)
            draw_busy_overlay(context, overlay);
        prompt_.draw(overlay);
        toasts_.draw(overlay);
        return modal;
    }

    std::span<const hui::ui::Hint> hints() const override
    {
        static const hui::ui::Hint kHints[] = {
            {hui::ui::Button::cross, "Change"},
            {hui::ui::Button::circle, "Back"},
        };
        return kHints;
    }

  private:
    void start_sync_all(Context &context)
    {
        join_sync_all();
        {
            std::lock_guard<std::mutex> lock(sync_mutex_);
            sync_req_root_ = context.settings.forwarders_root;
            sync_req_settings_ = context.settings;
            sync_status_ = "Scanning synced tiles...";
            sync_result_ = {};
        }
        sync_done_.store(false);
        syncing_all_ = true;
        build(context);
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, 1u << 20);
        if (pthread_create(&sync_thread_, &attr, &SettingsScreen::sync_all_entry, this) == 0)
            sync_running_ = true;
        else
            sync_done_.store(true);
        pthread_attr_destroy(&attr);
    }

    static void *sync_all_entry(void *arg)
    {
        auto *self = static_cast<SettingsScreen *>(arg);
        std::string root;
        Settings settings;
        {
            std::lock_guard<std::mutex> lock(self->sync_mutex_);
            root = self->sync_req_root_;
            settings = self->sync_req_settings_;
        }
        ra::BatchSyncResult res = ra::sync_all_forwarders(
            root, settings,
            [self](const std::string &status)
            {
                std::lock_guard<std::mutex> lock(self->sync_mutex_);
                self->sync_status_ = status;
            });
        {
            std::lock_guard<std::mutex> lock(self->sync_mutex_);
            self->sync_result_ = std::move(res);
        }
        self->sync_done_.store(true);
        return nullptr;
    }

    void join_sync_all()
    {
        if (sync_running_)
        {
            pthread_join(sync_thread_, nullptr);
            sync_running_ = false;
        }
    }

    void poll_sync_all(Context &context, hui::ui::Feedback &feedback)
    {
        if (!syncing_all_ || !sync_done_.load())
            return;
        join_sync_all();
        syncing_all_ = false;
        ra::BatchSyncResult res;
        {
            std::lock_guard<std::mutex> lock(sync_mutex_);
            res = std::move(sync_result_);
            sync_status_.clear();
        }
        if (res.ok)
        {
            feedback.play(hui::audio::Cue::complete);
            std::string title = "Synced " + std::to_string(res.synced_games) +
                                (res.synced_games == 1 ? " game" : " games");
            std::string detail = "+" + std::to_string(res.newly_unlocked) + " new " +
                                 (res.newly_unlocked == 1 ? "trophy" : "trophies");
            if (res.failed_games > 0)
                detail += " (" + std::to_string(res.failed_games) + " failed)";
            toasts_.push(hui::ui::StatusKind::success, title, detail);
        }
        else
        {
            feedback.play(hui::audio::Cue::error);
            toasts_.push(hui::ui::StatusKind::danger, "Could not sync trophies", res.error);
        }
        build(context);
    }

    void draw_busy_overlay(Context &context, hui::ui::Canvas &overlay) const
    {
        std::string status;
        {
            std::lock_guard<std::mutex> lock(sync_mutex_);
            status = sync_status_;
        }
        if (status.empty())
            status = "Syncing RetroAchievements...";

        const hui::gfx::Color white = hui::gfx::Color::rgb(0xffffff);
        hui::gfx::DrawList &list = overlay.list;
        const hui::gfx::Rect screen{0.0f, 0.0f, hui::gfx::kVirtualWidth, hui::gfx::kVirtualHeight};
        list.rounded_rect(screen, 0.0f, hui::gfx::Color::rgb(0x05070e, 0.65f));

        const hui::gfx::Rect card{(hui::gfx::kVirtualWidth - 680.0f) * 0.5f,
                                  (hui::gfx::kVirtualHeight - 260.0f) * 0.5f, 680.0f, 260.0f};
        list.shadow({card.x, card.y + 18.0f, card.w, card.h}, 32.0f, 48.0f,
                    hui::gfx::Color::rgb(0x000000, 0.55f));
        if (overlay.glass != 0)
            list.glass(overlay.glass, card, 32.0f, white);
        list.rounded_rect(card, 32.0f, hui::gfx::Color::rgb(0x111524, 0.84f));
        list.bordered_rect(card, 32.0f, hui::gfx::Color::rgb(0x000000, 0.0f), 1.5f,
                           white.with_alpha(0.20f));

        const float cx = card.cx();
        const float cy = card.y + 82.0f;
        const float radius = 32.0f;
        const float thickness = 6.0f;
        list.ring(cx, cy, radius, thickness, white.with_alpha(0.16f));
        const float start = context.settings.reduced_motion ? 0.0f : clock_ * 5.2f;
        const float sweep = context.settings.reduced_motion
                                ? 2.1f
                                : (1.85f + 0.55f * std::sin(clock_ * 2.6f));
        list.arc(cx, cy, radius, thickness, start, sweep, context.theme.accent, true);

        hui::ui::text(list, context.fonts.display, "Syncing PS5 Trophies", cx, card.y + 160.0f,
                      28.0f, white, hui::gfx::Align::center);
        hui::ui::text(list, context.fonts.regular, status, cx, card.y + 204.0f, 22.0f,
                      white.with_alpha(0.75f), hui::gfx::Align::center);
    }

    mutable hui::ui::Form form_;
    mutable hui::ui::InputPrompt prompt_;
    mutable hui::ui::ToastStack toasts_;
    float clock_ = 0.0f;

    bool syncing_all_ = false;
    bool sync_running_ = false;
    std::atomic<bool> sync_done_{false};
    pthread_t sync_thread_{};
    mutable std::mutex sync_mutex_;
    std::string sync_req_root_;
    Settings sync_req_settings_;
    std::string sync_status_;
    ra::BatchSyncResult sync_result_;
};

} // namespace

std::unique_ptr<Screen> make_settings_screen(Context &context)
{
    return std::make_unique<SettingsScreen>(context);
}

} // namespace fwd
