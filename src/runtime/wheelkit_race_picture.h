#pragma once

enum class WheelkitRacePicture { OutsideRace, Racing, Stalled };

inline WheelkitRacePicture wheelkit_race_picture(WheelkitRacePicture previous,
                                                 bool in_race, bool race_on, bool world_stale) {
    if (race_on) return WheelkitRacePicture::Racing;
    if (in_race && world_stale && previous != WheelkitRacePicture::OutsideRace)
        return WheelkitRacePicture::Stalled;
    return WheelkitRacePicture::OutsideRace;
}

class WheelkitRacePresent {
public:
    enum class Action { Centre, ThreeViews, Hold };

    Action next(WheelkitRacePicture picture, bool full_world) {
        if (picture != WheelkitRacePicture::Stalled || !full_world || !last_three_) {
            held_ = false;
            return picture == WheelkitRacePicture::Racing ? Action::ThreeViews : Action::Centre;
        }
        // Keep the last presented image once. Allow the returning world to draw in three views
        // even if the game thread has not sampled its new render timestamp yet.
        if (held_) return Action::ThreeViews;
        held_ = true;
        return Action::Hold;
    }

    void presented(bool three) { last_three_ = three; }

private:
    bool last_three_ = false;
    bool held_ = false;
};
