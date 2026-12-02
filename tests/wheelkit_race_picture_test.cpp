#include "wheelkit_race_picture.h"

#include <cstdio>

static int failures = 0;
#define CHECK(condition) do { if (!(condition)) { std::printf("line %d: %s\n", __LINE__, #condition); ++failures; } } while (0)

int main() {
    using Picture = WheelkitRacePicture;
    using Action = WheelkitRacePresent::Action;
    WheelkitRacePresent display;

    // A stale title card before the first race never inherits permission to hold the last image.
    auto picture = wheelkit_race_picture(Picture::OutsideRace, true, false, true);
    CHECK(picture == Picture::OutsideRace);
    CHECK(display.next(picture, true) == Action::Centre);

    // The first successful three-view present arms the hold. The missing interval only
    // changes the visual state, while race telemetry can still expire at the normal timeout.
    picture = wheelkit_race_picture(picture, true, true, false);
    CHECK(picture == Picture::Racing);
    CHECK(display.next(picture, true) == Action::ThreeViews);
    picture = wheelkit_race_picture(picture, true, false, true);
    CHECK(picture == Picture::Stalled);
    CHECK(display.next(picture, true) == Action::Centre);

    display.presented(true);
    CHECK(display.next(picture, true) == Action::Hold);
    picture = wheelkit_race_picture(picture, true, false, true);
    CHECK(display.next(picture, true) == Action::ThreeViews);
    display.presented(true);
    picture = wheelkit_race_picture(picture, true, true, false);
    CHECK(display.next(picture, true) == Action::ThreeViews);

    // A later stall can independently hold. A menu or title card must present immediately,
    // even when cabinet state still reflects the race for a tick.
    picture = wheelkit_race_picture(picture, true, false, true);
    CHECK(display.next(picture, true) == Action::Hold);
    CHECK(display.next(picture, false) == Action::Centre);
    display.presented(false);
    CHECK(display.next(picture, true) == Action::Centre);
    picture = wheelkit_race_picture(picture, false, false, true);
    CHECK(picture == Picture::OutsideRace);
    CHECK(display.next(picture, true) == Action::Centre);

    return failures != 0;
}
