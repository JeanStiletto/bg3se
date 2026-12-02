#pragma once
#include <array>
#include <chrono>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <string>

namespace bg3se::pad {
// Pad chords, owned the way the keyboard tables own keys: SDL holds no Lua or
// game objects, the client update renews a short lease, a captured release stays
// consumed. A chord is a held modifier (any button published as one) plus a
// button; a bare owned button has no modifier. Encoded chord: button +
// (modifier + 1) * 32, so modifier part 0 means bare.
// A modifier's press is held back. Released with no chord, it is replayed to
// the game as a press and, ReplayHold later, a release, unless the context
// binds the modifier alone: then the lone tap is the layer's command. Every press while a
// modifier is down belongs to the layer, bound or not, so a chord button can
// never reach the game (Y must not end the turn), even after the context ended.
class Input {
public:
    using Clock = std::chrono::steady_clock;
    using Time = Clock::time_point;
    static constexpr int Buttons = 32;
    static constexpr int Chords = Buttons * (Buttons + 1);
    using Bindings = std::array<bool, Chords>;
    struct Event { std::string Context; int Chord; };
    struct Replay { int Button; bool Pressed; int Which; Time Due; };
    enum class Action { Pass, Consume, Replay };
    static constexpr auto Lease = std::chrono::milliseconds(500);
    static constexpr auto ReplayHold = std::chrono::milliseconds(80);
    static constexpr size_t Capacity = 32;
    static constexpr size_t ReplayCapacity = 8;
    static constexpr int Chord(int button, int modifier = -1) { return button + (modifier + 1) * Buttons; }

    bool Publish(std::string context, Bindings bindings, Time now = Clock::now()) {
        std::lock_guard lock(mutex_); Expire(now);
        if (!focused_ || !enabled_) return false;
        if (context != context_ || bindings != bindings_) {
            Clear(); context_ = std::move(context); bindings_ = bindings;
            for (int chord = Buttons; chord < Chords; ++chord)
                if (bindings_[chord]) modifiers_[chord / Buttons - 1] = true;
        }
        deadline_ = now + Lease;
        return !context_.empty();
    }
    void Reset() { std::lock_guard lock(mutex_); Clear(); }
    // The off switch: everything passes to the game while it is off.
    void SetEnabled(bool enabled) { std::lock_guard lock(mutex_); enabled_ = enabled; Clear(); }
    bool Enabled() { std::lock_guard lock(mutex_); return enabled_; }
    bool Available() { std::lock_guard lock(mutex_); return focused_ && enabled_; }
    // A live, unexpired context: the layer is acting for a pad player right now.
    bool Owned(Time now = Clock::now()) {
        std::lock_guard lock(mutex_); Expire(now); return focused_ && !context_.empty();
    }
    void WindowFocus(bool focused) { std::lock_guard lock(mutex_); focused_ = focused; Forget(); }
    // A removed controller sends no releases; nothing it held may stay captured.
    void Disconnect() { std::lock_guard lock(mutex_); Forget(); }

    // Give the game a press and release of a button it never saw, such as its own
    // d-pad up (Jump) from a chord. Sent the way a lone modifier tap is replayed.
    bool Tap(int button, Time now = Clock::now()) {
        std::lock_guard lock(mutex_);
        if (button < 0 || button >= Buttons || replay_.size() + 2 > ReplayCapacity) return false;
        replay_.push_back({button, true, which_, now});
        replay_.push_back({button, false, which_, now + ReplayHold});
        return true;
    }

    Action Process(int button, bool pressed, int which = 0, Time now = Clock::now()) {
        std::lock_guard lock(mutex_); Expire(now);
        if (button < 0 || button >= Buttons) return Action::Pass;
        which_ = which;
        if (!pressed) {
            bool consume = captured_[button];
            down_[button] = captured_[button] = false;
            if (button != held_) return consume ? Action::Consume : Action::Pass;
            held_ = -1;
            // A hold that outlived its context, or that made a chord, is the
            // layer's; only a clean lone tap goes back to the game.
            if (used_ || holdSerial_ != serial_ || context_.empty()) return Action::Consume;
            // A context that binds the modifier alone takes its lone tap as a command.
            if (bindings_[Chord(button)]) { Enqueue(Chord(button)); return Action::Consume; }
            if (replay_.size() + 2 > ReplayCapacity) return Action::Consume;
            replay_.push_back({button, true, which, now});
            replay_.push_back({button, false, which, now + ReplayHold});
            return Action::Replay;
        }
        if (down_[button]) return captured_[button] ? Action::Consume : Action::Pass;
        down_[button] = true;
        if (held_ >= 0) {
            captured_[button] = true; used_ = true;
            int chord = Chord(button, held_);
            if (holdSerial_ == serial_ && !context_.empty() && bindings_[chord]) Enqueue(chord);
            return Action::Consume;
        }
        if (!focused_ || context_.empty()) return Action::Pass;
        if (modifiers_[button]) {
            held_ = button; used_ = false; holdSerial_ = serial_; captured_[button] = true;
            return Action::Consume;
        }
        if (!bindings_[Chord(button)]) return Action::Pass;
        captured_[button] = true; Enqueue(Chord(button));
        return Action::Consume;
    }
    std::optional<Event> Poll(Time now = Clock::now()) {
        std::lock_guard lock(mutex_); Expire(now);
        if (queue_.empty()) return {};
        auto event = std::move(queue_.front()); queue_.pop_front(); return event;
    }
    // The next replayed edge once it is due. Replays outlive contexts and focus:
    // a press already given back to the game always gets its release.
    std::optional<Replay> TakeReplay(Time now = Clock::now()) {
        std::lock_guard lock(mutex_);
        if (replay_.empty() || replay_.front().Due > now) return {};
        auto replay = replay_.front(); replay_.pop_front(); return replay;
    }

private:
    void Clear() { ++serial_; context_.clear(); bindings_.fill(false); modifiers_.fill(false); queue_.clear(); }
    void Forget() { Clear(); down_.fill(false); captured_.fill(false); held_ = -1; }
    void Expire(Time now) { if (!context_.empty() && now >= deadline_) Clear(); }
    void Enqueue(int chord) {
        if (queue_.size() >= Capacity) { Clear(); return; }
        queue_.push_back({context_, chord});
    }
    std::mutex mutex_;
    std::string context_;
    Bindings bindings_{};
    std::array<bool, Buttons> modifiers_{}, down_{}, captured_{};
    std::deque<Event> queue_;
    std::deque<Replay> replay_;
    uint64_t serial_{}, holdSerial_{};
    Time deadline_{};
    int held_{-1}, which_{};
    bool used_{}, focused_{true}, enabled_{true};
};
inline Input& GetInput() { static Input input; return input; }
}
