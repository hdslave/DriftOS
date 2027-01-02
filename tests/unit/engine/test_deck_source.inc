// Song, Player and Finger are the test harness from test_deck_source.cpp.
TEST_CASE("deck: a small pitch bend keeps the top end and fast play still rejects aliases", "[deck][nudge][key]")
{
    const auto level = [](double hz, double tempo, int key) {
        Song song(150000, 44100, tone(hz), 18);
        Player player(song);
        song.deck->setTempo(tempo);
        song.deck->setKey(key);
        song.deck->setPlaying(true);
        (void) player.run(100);
        const auto out = player.run(128);
        double energy = 0;
        for (float x : out)
            energy += static_cast<double>(x) * static_cast<double>(x);
        return std::sqrt(energy / static_cast<double>(out.size()));
    };
    const double normal = level(15500, 0, 0);
    CHECK(level(15500, 0.1, 0) > 0.95 * normal);
    CHECK(level(15500, 4, 0) > 0.9 * normal);
    CHECK(level(15500, 0, 1) > 0.85 * normal);
    CHECK(level(16700, 50, 0) < 0.005 * normal);
    CHECK(level(16700, 0, 7) < 0.005 * normal);
}

TEST_CASE("deck: grabbing a playing record brakes without playing a backwards tail", "[deck][scratch]")
{
    Song song(150000, 44100, tone(400));
    Player player(song);
    song.deck->setPlaying(true);
    (void) player.run(120);
    auto last = song.deck->state().position;
    const auto start = last;
    song.deck->grab(true);
    for (int i = 0; i < 50; ++i)
    {
        (void) player.run(1);
        const auto now = song.deck->state().position;
        CHECK(now >= last);
        last = now;
    }
    CHECK(last - start < 256);
    CHECK(peak(player.run(8)) == 0.0f);
}

TEST_CASE("deck: timed scratch strokes stay in tune through batched and stepped input", "[deck][scratch]")
{
    for (const double speed : {1.06, -0.25})
        for (const double ticks : {0.0, 120.0})
        {
            CAPTURE(speed, ticks);
            Song song(2000000, 44100, tone(800), 18);
            Finger finger(song, true);
            const auto out = finger.follow([=](double t) {
                const double at = speed * t;
                return 44100 * (ticks == 0 ? at : std::round(at * ticks) / ticks);
            }, 1.2);
            CHECK(frequency(out, 20000) == Catch::Approx(800 * std::abs(speed)).epsilon(0.01));
            CHECK(unevenness(out, 20000) < (ticks == 0 ? 0.005 : 0.08));
        }
}

TEST_CASE("deck: a regular jog with an occasional extra tick keeps a steady pitch", "[deck][scratch]")
{
    // Long runs of equal tick counts interspersed with one more or one less.
    struct Drag
    {
        double speed, interval = Finger::kReport, maxSpread = 0.015;
        bool live = false;
    };
    constexpr Drag drags[] = {{1.225}, {-1.51}, {1.795}, {1.51, 1.0 / 125, 0.007},
                              {-1.51, Finger::kReport, 0.012, true}, {1.51, 1.0 / 125, 0.007, true}};
    for (const auto& drag : drags)
    {
        const auto speed = drag.speed;
        CAPTURE(speed, drag.interval, drag.live);
        // Keep the whole stroke resident, including the long backward drag.
        Song song(600000, 44100, tone(400), 20);
        Finger finger(song, true, DeckSource::Grip::Platter);
        const int restarts = song.restarts;
        const auto out = finger.follow([=](double t) {
            constexpr double tick = 0.0009;
            return 44100 * tick * std::round(t * speed / tick);
        }, 1.2, nullptr, drag.interval, false, drag.live);
        CHECK(song.restarts == restarts);
        CHECK(frequency(out, 20000) == Catch::Approx(400 * std::abs(speed)).epsilon(0.01));
        CHECK(unevenness(out, 20000) < drag.maxSpread);
        if (drag.live)
        {
            // Check the onset as well. A brief pitch wobble can disappear
            // completely before the sustained pitch check starts.
            REQUIRE(out.size() >= 17640);
            const std::vector<float> opening(out.begin(), out.begin() + 17640);
            CHECK(unevenness(opening, 1764) < 0.06);
        }
    }
}

TEST_CASE("deck: sparse live counts at a steady speed keep their pitch on the first push", "[deck][scratch]")
{
    // Rounding and an occasional missing tick can look like acceleration.
    // Check the opening for wobble and the settled pitch once up to speed.
    constexpr double tick = 0.0009;
    for (const double speed : {-0.25, 0.25})
    {
        CAPTURE(speed);
        Song song(600000, 44100, tone(800), 20);
        Finger finger(song, true, DeckSource::Grip::Platter);
        const auto out = finger.follow([=](double t) { return 44100 * tick * std::round(t * speed / tick); },
                                       1.2, nullptr, 1.0 / 250, false, true);
        REQUIRE(out.size() > 20000);
        const std::vector<float> opening(out.begin(), out.begin() + 17640);
        CHECK(unevenness(opening, 1764) < 0.08);
        CHECK(frequency(out, 20000) == Catch::Approx(200).epsilon(0.01));
    }
}

TEST_CASE("deck: a scratch follows the hand through slow and quick reversals", "[deck][scratch]")
{
    // Measure phase and travel over complete cycles after the initial grab.
    // The UI still delivers the original timestamps one screen update at a time.
    struct Stroke
    {
        double travel, tick, maxDelay, minAmplitude;
        bool grouped = false; // several counts in one MIDI read
        bool live = false;
        double hz = 5.0;
        double report = Finger::kReport;
        double firstPush = 0.022;
    };
    constexpr Stroke strokes[] = {{0.014, 0, 0.034, 0.96}, {0.048, 0, 0.034, 0.96},
                                  {0.048, 1.0 / 120, 0.050, 0.89}, {0.048, 0.0009, 0.036, 0.97},
                                  {0.014, 0.0009, 0.037, 0.97}, {0.005, 0.0009, 0.047, 0.95},
                                  {0.002, 0.0009, 0.060, 0.78}, {0.014, 0.0009, 0.050, 0.94, true},
                                  {0.048, 0.0009, 0.009, 0.97, false, true, 5.0, Finger::kReport, 0.019},
                                  {0.014, 0.0009, 0.009, 0.97, false, true, 5.0, Finger::kReport, 0.0187},
                                  {0.048, 0.0009, 0.009, 0.93, false, true, 10.0, Finger::kReport, 0.017},
                                  {0.014, 0.0009, 0.009, 0.93, false, true, 10.0, Finger::kReport, 0.0188},
                                  {0.005, 0.0009, 0.009, 0.98, false, true},
                                  {0.005, 0.0009, 0.009, 0.90, false, true, 10.0},
                                  {0.005, 0.0009, 0.009, 0.95, false, true, 5.0, 1.0 / 125, 0.036},
                                  // Just four or five counts from one end to the other.
                                  {0.002, 0.0009, 0.009, 0.92, false, true, 5.0, Finger::kReport, 0.026},
                                  {0.002, 0.0009, 0.009, 0.88, false, true, 10.0, Finger::kReport, 0.026}};
    for (const auto& stroke : strokes)
    {
        const double omega = 2.0 * kPi * stroke.hz;
        Song song(2000000, 44100, tone(400), 18);
        using Grip = DeckSource::Grip;
        Finger finger(song, true, stroke.tick == 0.0009 ? Grip::Platter : Grip::Panel);
        std::vector<std::int64_t> path;
        (void) finger.follow([&](double t) {
            const double at = stroke.travel * (1.0 - std::cos(omega * t));
            return 44100 * (stroke.tick == 0 ? at : std::round(at / stroke.tick) * stroke.tick);
        }, 2.4, &path, stroke.report, stroke.grouped, stroke.live);
        double inPhase = 0, quadrature = 0;
        int count = 0;
        for (std::size_t i = 0; i < path.size(); ++i)
        {
            const double t = static_cast<double>((i + 1) * kBlockFrames) / 44100;
            if (t <= 0.4 || t > 2.4)
                continue;
            const double offset = 1.0 - static_cast<double>(path[i] - 400000) / (44100 * stroke.travel);
            inPhase += offset * std::cos(omega * t);
            quadrature += offset * std::sin(omega * t);
            ++count;
        }
        REQUIRE(count > 1000);
        const double delay = std::atan2(quadrature, inPhase) / omega;
        const double amplitude = 2.0 * std::hypot(inPhase, quadrature) / count;
        CAPTURE(stroke.travel, stroke.hz, stroke.tick, stroke.grouped, stroke.live, stroke.report, delay, amplitude);
        CHECK(delay >= 0.0);
        CHECK(delay < stroke.maxDelay);
        CHECK(amplitude > stroke.minAmplitude);
        CHECK(amplitude < 1.01);
        if (stroke.live)
        {
            // Check the first push and pull separately. The settled phase
            // measurement would miss a sluggish start, first return or handoff.
            const auto middle = 400000.0 + 44100.0 * stroke.travel;
            for (int pass = 0; pass < 3; ++pass)
            {
                const double crossing = (0.25 + 0.5 * pass) / stroke.hz;
                const double limit = pass == 0 ? stroke.firstPush : pass == 1 ? 0.009 : 0.010;
                // Interpolate between block ends. Rounding up would hide
                // almost another 1.5 ms of lag on a very short scratch.
                const double deadline = (crossing + limit) * 44100 / kBlockFrames;
                const auto block = static_cast<std::size_t>(deadline);
                REQUIRE(block > 0);
                REQUIRE(block < path.size());
                const double before = static_cast<double>(path[block - 1]);
                const double after = static_cast<double>(path[block]);
                const double at = before + (deadline - static_cast<double>(block)) * (after - before);
                CAPTURE(pass, before, after, at);
                CHECK((pass == 1 ? -1.0 : 1.0) * (at - middle) > 0.0);
            }
            // Remaining position variation after removing the mean and the
            // fitted sinusoid. A jerky staircase can pass a phase test alone.
            double sum = 0, energy = 0;
            for (std::size_t i = 0; i < path.size(); ++i)
            {
                const double t = static_cast<double>((i + 1) * kBlockFrames) / 44100;
                if (t <= 0.4 || t > 2.4)
                    continue;
                const double offset = 1.0 - static_cast<double>(path[i] - 400000) / (44100 * stroke.travel);
                const double residual = offset - amplitude * std::cos(omega * (t - delay));
                sum += residual;
                energy += residual * residual;
            }
            const double mean = sum / count;
            const double variation = std::sqrt(std::max(0.0, energy / count - mean * mean));
            CHECK(variation < (stroke.travel < 0.003 ? 0.05 : 0.03));
            (void) finger.run(200);
            CHECK(peak(finger.run(40)) == 0.0f);
            CHECK(song.deck->state().held);
        }
    }
}

TEST_CASE("deck: an abrupt hold on the first or a repeated live jog turn settles on the last count", "[deck][scratch]")
{
    for (const double travel : {0.002, 0.005, 0.014, 0.048})
        for (const double stop : {0.14, 0.17, 0.65, 0.75})
        {
            CAPTURE(travel, stop);
            Song song(2000000, 44100, tone(400), 18);
            Finger finger(song, true, DeckSource::Grip::Platter);
            double held = 0;
            const auto out = finger.follow([&](double t) {
                if (t < stop)
                    held = 44100 * 0.0009 * std::round(travel * (1.0 - std::cos(10 * kPi * t)) / 0.0009);
                return held;
            }, stop + 0.2, nullptr, Finger::kReport, false, true);
            const double settling = stop < 0.2 ? 0.045 : 0.065;
            CHECK(peak(out, static_cast<std::size_t>((stop + settling) * 44100)) < 0.0001f);
            CHECK(peak(out, static_cast<std::size_t>((stop + 0.09) * 44100)) == 0.0f);
            CHECK(std::abs(static_cast<double>(song.deck->state().position - 400000) - held) <= 1.0);
            CHECK(song.deck->state().held);
        }
}

TEST_CASE("deck: the live jog only continues an accepted touch", "[deck][scratch]")
{
    Song song(2000000, 44100, tone(400), 18);
    Finger finger(song, true, DeckSource::Grip::Platter);
    auto& deck = *song.deck;
    auto& motion = finger.motion;
    const auto here = deck.state().position;
    const auto now = finger.player.ctx.timeNs;
    motion.enable(true);
    const auto touch = motion.append(now, {0x90, 54, 127});
    motion.publish();
    deck.drag(0, now, {&motion, touch, 0xb022, 0x8036, 39.69});
    (void) finger.run(1);
    SECTION("published counts sound before the UI and never repeat")
    {
        const auto first = motion.append(now, {0xb0, 34, 70});
        const auto last = motion.append(now, {0xb0, 34, 68});
        CHECK(peak(finger.run(4)) == 0.0f);
        motion.publish();
        CHECK(peak(finger.run(18)) > 0.01f);
        (void) finger.run(100);
        CHECK(std::abs(deck.state().position - here - 397) < 3);
        deck.drag(6 * 39.69, now, {&motion, first, 0xb022, 0x8036, 39.69});
        deck.drag(10 * 39.69, now, {&motion, last, 0xb022, 0x8036, 39.69});
        CHECK(peak(finger.run(60)) == 0.0f);
        CHECK(std::abs(deck.state().position - here - 397) < 3);
        return;
    }
    SECTION("a held deck lifts on note off before the screen catches up")
    {
        motion.append(now, {0xb6, 31, 65});
        motion.append(now, {0x80, 54, 64});
        (void) finger.run(1);
        REQUIRE(deck.state().held); // not published
        motion.publish();
        (void) finger.run(1);
        CHECK_FALSE(deck.state().held);
        CHECK(deck.state().position == here);
        return;
    }
    SECTION("a velocity-zero lift respects the last tick and stops the live read")
    {
        const auto last = motion.append(now, {0xb0, 34, 70});
        motion.append(now, {0x90, 54, 0});
        motion.append(now, {0xb0, 34, 100});
        motion.publish();
        CHECK(peak(finger.run(12)) > 0.01f);
        (void) finger.run(220);
        REQUIRE_FALSE(deck.state().held);
        const auto stopped = deck.state().position;
        CHECK(stopped > here + 40);
        CHECK(stopped < here + 1000);
        deck.drag(6 * 39.69, now, {&motion, last, 0xb022, 0x8036, 39.69});
        deck.grab(false, DeckSource::Grip::Platter);
        CHECK(peak(finger.run(20)) == 0.0f);
        CHECK(deck.state().position == stopped);
        return;
    }
    SECTION("a future release waits for its audio block")
    {
        motion.append(now + 8'000'000, {0x80, 54, 0});
        motion.publish();
        (void) finger.run(3);
        CHECK(deck.state().held);
        (void) finger.run(5);
        CHECK_FALSE(deck.state().held);
        return;
    }
    SECTION("a note from another deck still blocks the early read")
    {
        motion.append(now, {0x81, 54, 0});
        motion.append(now, {0x80, 54, 0});
        motion.publish();
        (void) finger.run(10);
        CHECK(deck.state().held);
        return;
    }
    SECTION("the last absolute position survives a full queue")
    {
        for (int i = 1; i <= 160; ++i)
        {
            const auto serial = motion.append(now, {0xb0, 34, 65});
            deck.drag(i * 39.69, now, {&motion, serial, 0xb022, 0x8036, 39.69});
        }
        motion.publish();
        (void) finger.run(180);
        CHECK(std::abs(deck.state().position - here - 6350) < 4);
        return;
    }
    SECTION("a learned count cannot replay after resuming")
    {
        motion.enable(false);
        motion.append(now, {0xb0, 34, 70});
        motion.publish();
        motion.enable(true);
    }
    SECTION("a release in the same read stops further counts") { motion.append(now, {0x80, 54, 0}); }
    SECTION("the rim cannot become a scratch") { motion.append(now, {0xb0, 33, 71}); }
    SECTION("a damaged read or a reconnected port cannot continue the grab") { motion.interrupt(); }
    SECTION("learning suspends early delivery") { motion.enable(false); }
    SECTION("a wrapped history waits for the UI")
    {
        for (int i = 0; i < 64; ++i)
            motion.append(now, {0xb0, 34, 68});
    }
    SECTION("panel takeover discards late wheel movement") { deck.grab(true); }
    motion.append(now, {0xb0, 34, 70});
    motion.publish();
    CHECK(peak(finger.run(48)) == 0.0f);
    CHECK(deck.state().position == here);
}

TEST_CASE("deck: an immediate jog lift keeps the tap level in both directions", "[deck][scratch]")
{
    for (const int counts : {1, -1, 4, -4, 11, -11})
    {
        CAPTURE(counts);
        // DC measures the envelope independently of phase at the cue.
        Song song(900000, 44100, [](std::int64_t) { return 0.5; }, 18);
        Finger finger(song, true, DeckSource::Grip::Platter);
        auto& motion = finger.motion;
        auto& deck = *song.deck;
        motion.enable(true);
        const auto now = finger.player.ctx.timeNs;
        const auto touch = motion.append(now, {0x90, 54, 127});
        motion.publish();
        deck.drag(0, now, {&motion, touch, 0xb022, 0x8036, 39.69});
        (void) finger.run(1);
        const auto here = deck.state().position;
        const auto when = finger.player.ctx.timeNs;
        motion.append(when, {0xb0, 34, static_cast<std::uint8_t>(64 + counts)});
        motion.append(when, {0x80, 54, 0});
        motion.publish();
        const auto attack = peak(finger.run(4));
        CHECK(attack >= (std::abs(counts) == 1 ? 0.026f : std::abs(counts) == 4 ? 0.350f : 0.49f));
        CHECK(attack < 0.501f);
        CHECK(peak(finger.run(200)) < 0.501f);
        CHECK_FALSE(deck.state().held);
        CHECK((deck.state().position - here) * counts > 0);
        CHECK(peak(finger.run(8)) == 0.0f);
        if (counts == 1)
        {
            // A new held stroke starts with its ordinary gain curve.
            Song fresh(900000, 44100, [](std::int64_t) { return 0.5; }, 18);
            Finger reference(fresh, true, DeckSource::Grip::Platter);
            const auto oneTick = [](Finger& stroke)
            {
                auto& live = stroke.motion;
                auto& source = *stroke.player.song.deck;
                live.enable(true);
                const auto time = stroke.player.ctx.timeNs;
                const auto press = live.append(time, {0x90, 54, 127});
                live.publish();
                source.grab(true, DeckSource::Grip::Platter);
                source.drag(0, time, {&live, press, 0xb022, 0x8036, 39.69});
                (void) stroke.run(1);
                live.append(stroke.player.ctx.timeNs, {0xb0, 34, 65});
                live.publish();
                return peak(stroke.run(4));
            };
            const auto ordinary = oneTick(reference);
            REQUIRE(ordinary > 0.016f);
            CHECK(ordinary < attack);
            CHECK(oneTick(finger) == Catch::Approx(ordinary).margin(1e-6));
        }
    }
}

TEST_CASE("deck: a quick platter cut and its lift can share a MIDI batch", "[deck][scratch]")
{
    using Grip = DeckSource::Grip;
    Song song(2000000, 44100, tone(400), 18);
    Finger finger(song, true);
    auto& deck = *song.deck;
    const auto here = deck.state().position;
    const auto now = finger.player.ctx.timeNs;
    deck.grab(true, Grip::Platter);
    SECTION("the final counts sound, then the motor lets the paused song stop")
    {
        deck.drag(3 * 39.69, now);
        deck.drag(6 * 39.69, now);
        deck.grab(false, Grip::Platter);
        const auto cut = finger.run(24);
        CHECK(peak(cut) > 0.02f);
        CHECK(deck.state().position > here + 40);
        (void) finger.run(240);
        CHECK_FALSE(deck.state().held);
        CHECK(peak(finger.run(24)) == 0.0f);
    }
    SECTION("stopping after a short reversal settles on the last count in silence")
    {
        deck.drag(6 * 39.69, now);
        (void) finger.run(15);
        deck.drag(2 * 39.69, finger.player.ctx.timeNs);
        (void) finger.run(150);
        CHECK(deck.state().held);
        CHECK(std::abs(deck.state().position - here - 79) < 3);
        CHECK(peak(finger.run(24)) == 0.0f);
    }
    SECTION("the next hand owns its own position and release")
    {
        deck.drag(5000, now);
        deck.grab(false, Grip::Platter);
        deck.grab(true);
        deck.drag(-2000, now);
        (void) finger.run(200);
        CHECK(deck.state().held);
        CHECK(std::abs(deck.state().position - here + 2000) < 4);
    }
    SECTION("a full queue cannot strand a touch")
    {
        for (int i = 1; i <= 300; ++i)
            deck.drag(i * 39.69, now);
        deck.grab(false, Grip::Platter);
        (void) finger.run(240);
        CHECK_FALSE(deck.state().held);
    }
    SECTION("disconnect cancels immediately even with a lift pending")
    {
        deck.drag(1000, now);
        deck.grab(false, Grip::Platter);
        deck.grab(false);
        CHECK(peak(finger.run(30)) == 0.0f);
        CHECK_FALSE(deck.state().held);
        CHECK(deck.state().position == here);
    }
}

TEST_CASE("deck: a slow scratch changes direction without losing the stroke", "[deck][scratch]")
{
    Song song(2000000, 44100, tone(400), 18);
    Finger finger(song, true);
    constexpr double travel = 0.028 * 44100;
    for (int i = 1; i <= 10; ++i)
    {
        const double at = (i % 2 ? travel : 0.0);
        (void) finger.follow([=](double t) {
            return at + (travel - 2 * at) * 0.5 * (1 + std::cos(2 * kPi * 5 * t));
        }, 0.1);
        if (i > 1)
            CHECK(std::abs(static_cast<double>(song.deck->state().position - 400000) - at) < 0.45 * travel);
    }
}

TEST_CASE("deck: STOP clears a slipping loop and PLAY resumes at the marked cue", "[engine][driftmix]")
{
    Song song(1000000, 44100, tone(301), 19);
    Player player(song);
    auto& d = *song.deck;
    player.run(4);
    d.seek(22050);
    player.run(4);
    d.cue(true);
    d.cue(false);
    player.run(4);
    REQUIRE(d.state().cue == 22050);
    song.grid->publish({22050, 0});
    d.transport(true);
    player.run(100);
    d.loop(base::LoopAction::Slip);
    d.loop(base::LoopAction::Auto, 32);
    player.run(40);
    REQUIRE(d.state().loop.active);
    d.transport(false);
    player.run(60);
    CHECK_FALSE(d.state().playing);
    CHECK_FALSE(d.state().loop.active);
    CHECK(d.state().position == 22050);
    d.transport(true);
    player.run(10);
    CHECK(d.state().position == 22050 + 10 * kBlockFrames);
    d.transport(false);
    d.cue(true);
    d.transport(false);
    d.cue(false);
    player.run(8);
    CHECK_FALSE(d.state().playing);
    CHECK_FALSE(d.state().cueing);
    CHECK(d.state().position == 22050);
}

TEST_CASE("deck: an auto loop after a cold seek never needs a second seek", "[driftmix][loop-start]")
{
    Song song(1000000, 44100, [](std::int64_t) { return 0.25; }, 17);
    song.grid->publish({22050, 0});
    Player player(song);
    auto& d = *song.deck;
    d.setPlaying(true);
    player.run(24);
    d.seek(180000); // just past a beat, earlier than the start of the new decode window
    player.run(40);
    REQUIRE(d.state().playing);
    REQUIRE_FALSE(d.state().waiting);
    REQUIRE(d.state().position > 176400);
    REQUIRE(d.state().position < 187425);
    const auto seeks = song.restarts;
    d.loop(base::LoopAction::Auto, 8);
    const auto audio = player.run(1300, false); // already buffered, no decoder assistance
    REQUIRE(d.state().loop.active);
    CHECK(d.state().loop.in == 198450);
    CHECK_FALSE(d.state().waiting);
    CHECK(*std::min_element(audio.begin(), audio.end()) > 0.24f);
    song.serve();
    CHECK(song.restarts == seeks);
}

TEST_CASE("deck: a fully buffered loop keeps sounding during a read stall at its end", "[driftmix][loop-start]")
{
    Song song(1000000, 44100, [](std::int64_t) { return 0.25; }, 17);
    song.grid->publish({22050, 0});
    Player player(song);
    song.serve(22050 + 32); // enough interpolation taps, less than the ordinary fade reserve
    song.deck->setPlaying(true);
    player.run(60, false);
    song.deck->loop(base::LoopAction::Auto, 8);
    const auto audio = player.run(1120, false);
    CHECK(song.deck->state().loop.active);
    CHECK_FALSE(song.deck->state().waiting);
    CHECK(*std::min_element(audio.begin(), audio.end()) > 0.24f);
}

TEST_CASE("deck: slip returns on the beat to a place that is no longer decoded", "[engine][deck][driftmix][slip-return]")
{
    enum Detour { Pause, Scratch, HotCue, Loop };
    const auto detour = GENERATE(Pause, Scratch, HotCue, Loop);
    CAPTURE(detour);
    Song song(120 * 20672, 44100, tone(200), 17); // three seconds of it are kept
    Player player(song);
    song.grid->publish({20671.3, 100});
    auto& d = *song.deck;
    const auto place = [&] { return static_cast<double>(d.state().position); };
    d.setHotCue(3, 1500000);
    d.loop(base::LoopAction::Slip);
    d.setPlaying(true);
    player.run(700);
    double expected = place();
    const auto run = [&](int blocks, bool serve = true) {
        const auto out = player.run(blocks, serve);
        expected += blocks * kBlockFrames;
        return peak(out, out.size() - kBlockFrames);
    };
    const auto leave = [&](Detour how) {
        if (how == Pause)
            d.setPlaying(false);
        else if (how == Scratch)
            d.grab(true);
        else if (how == HotCue)
            d.holdHotCue(3, true);
        else
            d.loop(base::LoopAction::Auto, 8);
    };
    const auto comeBack = [&](Detour how) {
        if (how == Pause)
            d.setPlaying(true);
        else if (how == Scratch)
            d.grab(false);
        else if (how == HotCue)
            d.holdHotCue(3, false);
        else
            d.loop(base::LoopAction::Reloop);
    };
    const auto isBack = [&] {
        CHECK(run(50) > 0.4f);
        CHECK(d.state().playing);
        CHECK_FALSE(d.state().waiting);
        const double late = expected - place();
        CAPTURE(late / 44.1); // ms
        CHECK(std::abs(late) <= 1.0);
    };
    for (int round = 0; round < 2; ++round)
    {
        CAPTURE(round);
        leave(detour);
        run(3000);
        CHECK(std::abs(static_cast<double>(d.state().loop.returning) - expected) <= 1.0);
        comeBack(detour);
        CHECK(run(200, false) == 0.0f); // the stick takes 0.3 s
        CHECK(d.state().waiting);
        CHECK(std::abs(place() - expected) <= 1.0);
        isBack();
    }

    // Away again before it is back: it still returns to where the song would be.
    for (const auto again : {Pause, Scratch, HotCue})
    {
        CAPTURE(again);
        leave(detour);
        run(3000);
        comeBack(detour);
        run(20, false);
        leave(again);
        run(60, false);
        comeBack(again);
        run(200, false);
        isBack();
    }

    // The song ends while it is read.
    d.seek(song.frames - 3400 * kBlockFrames);
    player.run(300);
    leave(detour);
    run(3000);
    comeBack(detour);
    run(200, false);
    run(50);
    CHECK_FALSE(d.state().playing);
    CHECK(d.state().position == song.frames);
}

TEST_CASE("deck: with SYNC slip returns on the sequencer's beat after a read", "[engine][deck][driftmix][slip-return]")
{
    Song song(6000000, 44100, tone(200), 17);
    const dsp::BeatGrid grid {22050.5, 5000};
    song.grid->publish(grid);
    Player player(song);
    auto& d = *song.deck;
    player.ctx.bpm = 124;
    player.ctx.playing = true;
    d.setHotCue(3, 4000000);
    d.setSync(true);
    d.loop(base::LoopAction::Slip);
    player.run(10);
    d.setPlaying(true);
    player.run(1500);
    const auto offNow = [&] { return off(player, grid, player.ctx.ppqStart); };
    REQUIRE(std::abs(offNow()) < 0.003);
    const auto from = grid.beatsAt(static_cast<double>(d.state().position));
    const auto began = player.ctx.ppqStart;
    d.holdHotCue(3, true);
    player.run(3000);
    d.holdHotCue(3, false);
    player.run(200, false);
    player.run(50);
    CHECK_FALSE(d.state().waiting);
    CHECK(std::abs(offNow()) < 0.005);
    CHECK(grid.beatsAt(static_cast<double>(d.state().position)) - from ==
          Catch::Approx(player.ctx.ppqStart - began).margin(0.005));
}

TEST_CASE("deck: a command flood cannot strand a held hot cue", "[engine][deck][driftmix][ddj]")
{
    Song song(300000, 44100, tone(215), 18);
    Player player(song);
    auto& deck = *song.deck;
    deck.loop(base::LoopAction::Slip);
    deck.setPlaying(true);
    player.run(20);
    deck.setHotCue(3, 11000);
    deck.holdHotCue(3, true);
    player.run(10);
    REQUIRE(deck.state().position == 11000 + 10 * kBlockFrames);
    for (int i = 0; i < 40; ++i)
        deck.setKey(0);
    deck.holdHotCue(3, false);
    player.run(1);
    CHECK(deck.state().position == 31 * kBlockFrames);
}

TEST_CASE("deck: quantized PLAY matches the nearest bar of the internal clock", "[engine][deck][driftmix][sync][bar-start]")
{
    Song song(400000, 44100, [](std::int64_t) { return 0.5; }, 18);
    Player player(song);
    auto& d = *song.deck;
    constexpr int beat = 22050;
    song.grid->publish({beat, 0});
    d.setSync(true);
    player.ctx.internalDeckClock = player.ctx.playing = true;
    player.ctx.ppqStart = 5.25;
    SECTION("Enter the master's bar and beat on the first frame and keep the stored cue")
    {
        d.transport(true);
        const auto out = player.run(1);
        REQUIRE(out.front() > 0);
        CHECK_FALSE(d.state().waiting);
        CHECK(d.state().position == Catch::Approx(5.25 * beat + kBlockFrames).margin(1));
        d.transport(false);
        player.run(7);
        CHECK(d.state().position == 0);
    }
    SECTION("Choose the nearest occurrence in either direction across phrase boundaries")
    {
        const bool back = GENERATE(true, false);
        d.seek((back ? 7 : 14) * beat);
        player.ctx.ppqStart = back ? 33.5 : 32.25;
        d.transport(true);
        player.run(5);
        CHECK_FALSE(d.state().waiting);
        CHECK(d.state().position == Catch::Approx((back ? 1.5 : 16.25) * beat + 5 * kBlockFrames).margin(1));
    }
    SECTION("Use a playable occurrence at each end of the song")
    {
        const bool end = GENERATE(true, false);
        d.seek(end ? song.frames - 1 : 0);
        player.ctx.ppqStart = end ? 3 : 15;
        d.transport(true);
        player.run(5);
        CHECK(d.state().position == (end ? 3 : 15) * beat + 5 * kBlockFrames);
    }
    SECTION("A one-bar loop keeps its boundaries and matches the beat within it")
    {
        d.loop(base::LoopAction::Auto, 32);
        d.transport(true);
        player.run(2);
        REQUIRE(d.state().loop.active);
        CHECK(d.state().loop.in == 0);
        CHECK(d.state().loop.out == 4 * beat);
        CHECK(d.state().position == Catch::Approx(1.25 * beat + 2 * kBlockFrames).margin(1));
    }
    SECTION("Half and double speed grids use the master's quarters")
    {
        song.grid->publish({GENERATE(11025.0, 44100.0), 0});
        d.transport(true);
        player.run(2);
        CHECK(d.state().position == Catch::Approx(5.25 * beat + 2 * kBlockFrames).margin(1));
    }
    SECTION("A cold read advances with the master and needs only one seek")
    {
        player.run(1);
        const int before = song.restarts;
        player.ctx.ppqStart = 13.25;
        d.transport(true);
        CHECK(peak(player.run(8, false)) == 0);
        REQUIRE(d.state().waiting);
        player.ctx.deckStartBars = 0;
        CHECK(peak(player.run(2)) > 0);
        CHECK(song.restarts == before + 1);
        CHECK(d.state().position == Catch::Approx(13.25 * beat + 10 * kBlockFrames).margin(1));
    }
    SECTION("A clock stop cancels BAR before the first audio arrives")
    {
        d.transport(true);
        REQUIRE(peak(player.run(2, false)) == 0);
        REQUIRE(d.state().waiting);
        player.ctx.playing = false;
        CHECK(peak(player.run(10)) == 0);
        CHECK_FALSE(d.state().playing);
        CHECK(d.state().position == 0);
    }
    SECTION("A clock stop leaves a buffering free or BEAT deck alone")
    {
        if (GENERATE(true, false))
            d.setSync(false);
        else
            player.ctx.deckStartBars = 0;
        d.transport(true);
        REQUIRE(peak(player.run(1, false)) == 0);
        player.ctx.playing = false;
        CHECK(peak(player.run(2)) > 0);
        CHECK(d.state().playing);
    }
    SECTION("A slow decoder keeps the SYNC START setting from the press")
    {
        const bool bar = GENERATE(true, false);
        player.ctx.deckStartBars = bar ? 4 : 0;
        d.transport(true);
        REQUIRE(peak(player.run(1, false)) == 0);
        REQUIRE(d.state().waiting);
        player.ctx.deckStartBars = bar ? 0 : 4;
        CHECK(peak(player.run(2)) > 0);
        CHECK(d.state().position == Catch::Approx((bar ? 5.25 : 0.25) * beat + 3 * kBlockFrames).margin(1));
    }
    SECTION("STOP and PLAY during a fade use the counter when the fade ends")
    {
        player.ctx.ppqStart = 0;
        d.transport(true);
        REQUIRE(peak(player.run(8)) > 0);
        player.ctx.ppqStart = 5.25;
        d.transport(false);
        d.transport(true);
        const auto out = player.run(7);
        CHECK(peak(out, DeckSource::kFadeFrames) > 0);
        CHECK_FALSE(d.state().waiting);
        CHECK(d.state().position == Catch::Approx(5.25 * beat + 7 * kBlockFrames).margin(1));
    }
    SECTION("An external clock or QUANTIZE off still joins the nearest beat immediately")
    {
        if (GENERATE(true, false))
            player.ctx.internalDeckClock = false;
        else
            d.setQuantize(false);
        d.setPlaying(true);
        CHECK(peak(player.run(1)) > 0);
        CHECK(d.state().position == Catch::Approx(0.25 * beat + kBlockFrames).margin(1));
    }
}

TEST_CASE("deck: a synced loop keeps its pitch as the beat estimate settles", "[engine][deck][driftmix][sync]")
{
    Song song(3000000, 44100, tone(440), 20);
    Player player(song);
    auto& deck = *song.deck;
    const dsp::BeatGrid initial {22050, 1200};
    song.grid->publish(initial, dsp::SongGrid::Stage::Estimate);
    player.ctx.playing = true;
    player.ctx.bpm = 120;
    deck.setSync(true);
    deck.setPlaying(true);
    player.run(700);
    deck.loop(base::LoopAction::Auto, 128);
    player.run(12000); // already twice around the loop
    REQUIRE(deck.state().loop.active);
    const auto start = deck.state().loop.in;

    // A fixed clock and a steady tone, while the estimated kick times and beat length vary.
    for (const double move : {220.0, -255.0, 130.0, -191.0})
    {
        song.grid->publish({initial.beat + move / 10.0, initial.downbeat + move}, dsp::SongGrid::Stage::Estimate);
        const auto out = player.run(120);
        CAPTURE(move);
        CHECK(deck.beatGrid() == initial);
        CHECK(frequency(out, 0) == Catch::Approx(440.0).margin(0.5));
        CHECK(std::abs(deck.state().bend) < 0.001);
        player.run(560);
    }
    const dsp::BeatGrid final {22052.5, 1320};
    song.grid->publish(final);
    player.run(120);
    CHECK(std::abs(deck.state().bend) < 0.00051);
    player.run(6900);
    const auto state = deck.state();
    CHECK(state.loop.in == start);
    CHECK(deck.beatGrid() == final);
    CHECK(state.loop.out - start == std::llround(16 * final.beat));
    CHECK(std::abs(off(player, final, player.ctx.ppqStart)) < 0.001);
    CHECK_FALSE(state.waiting);
}

TEST_CASE("deck: only continuous synced playback holds an unfinished grid", "[engine][deck][driftmix][sync]")
{
    using Stage = dsp::SongGrid::Stage;
    Song song(500000, 44100, tone(440), 18);
    Player player(song);
    auto& deck = *song.deck;
    player.ctx.bpm = 120;
    deck.setTempo(-10);
    deck.setSync(true);
    deck.setPlaying(true);
    player.run(100);
    CHECK(deck.state().speed == Catch::Approx(0.9));
    song.grid->publish({22050, 0}, Stage::Estimate);
    player.run(200);
    REQUIRE(deck.state().speed == Catch::Approx(1.0));
    song.grid->publish({}, Stage::Estimate); // a scan with no answer must not drop to the manual tempo
    player.run(120);
    CHECK(deck.state().speed == Catch::Approx(1.0));
    song.grid->publish({21000, 0}, Stage::Estimate);
    player.run(120);
    CHECK(deck.state().speed == Catch::Approx(1.0));
    SECTION("pause")
    {
        deck.setPlaying(false);
        player.run(20);
        deck.setPlaying(true);
    }
    SECTION("sync off and back on")
    {
        deck.setSync(false);
        player.run(120);
        CHECK(deck.state().speed == Catch::Approx(0.9));
        deck.setSync(true);
    }
    SECTION("mark beat one")
    {
        deck.setBeatOne(21000);
    }
    player.run(200);
    CHECK(deck.beatGrid().beat == 21000);
    CHECK(deck.state().speed == Catch::Approx(120.0 / 126.0));
    song.grid->publish({}); // a final rejection still counts
    player.run(120);
    CHECK(deck.state().speed == Catch::Approx(0.9));
}

TEST_CASE("deck: a dotted beat loop never fights the internal clock on a wrap", "[engine][deck][driftmix][sync]")
{
    using Action = base::LoopAction;
    Song song(300000, 44100, tone(440), 18);
    Player player(song);
    auto& deck = *song.deck;
    song.grid->publish({24000, 0});
    player.ctx.playing = true;
    player.ctx.bpm = 110.25; // 24000 frames per beat, including an integral half-loop
    deck.setSync(true);
    deck.setPlaying(true);
    deck.loop(Action::Auto, 12); // 1.5 beats
    const auto check = [&](int length) {
        for (int i = 1; i <= 6; ++i)
        {
            player.run(375); // one clock beat, back at the start after all six
            const auto state = deck.state();
            CAPTURE(length, i);
            REQUIRE(state.loop.active);
            CHECK(state.loop.out - state.loop.in == length);
            CHECK(state.position == (i * 24000) % length);
            CHECK(std::abs(state.bend) < 1e-6);
        }
    };
    check(36000);
    deck.loop(Action::Half);
    check(18000);
    deck.loop(Action::Double);
    check(36000);
}

TEST_CASE("deck: joined audio workers can exchange a deck with live mixer commands", "[driftmix][deck][deck-handoff]")
{
    Song song(44100, 44100, tone(330));
    Player player(song);
    song.serve();
    song.deck->setPlaying(true);
    for (int i = 0; i < 4; ++i)
    {
        song.deck->hotCue(i);
        REQUIRE(song.deck->pad(engine::fxbank::XyField::X, 0.1f * static_cast<float>(i)));
        std::vector<float> out;
        const auto render = [&] { out = player.run(2, false); };
        if ((i & 1) == 0)
            render();
        else
        {
            std::thread helper(render);
            helper.join();
        }
        REQUIRE(peak(out) > 0.01f);
        DeckSource::Mark mark;
        REQUIRE(song.deck->nextMark(mark));
        CHECK(mark.hotCue == i);
        CHECK_FALSE(song.deck->nextMark(mark));
    }
}

TEST_CASE("deck: a jump by beats beyond the decoded part comes in on the beat", "[engine][deck][driftmix][beat-jump]")
{
    constexpr double kBeat = 20671.3;
    Song song(120 * 20672, 44100, tone(200), 17); // three seconds of it are kept
    Player player(song);
    song.grid->publish({kBeat, 100});
    auto& d = *song.deck;
    const auto place = [&] { return static_cast<double>(d.state().position); };
    d.setPlaying(true);
    auto out = player.run(700);
    double expected = place();
    const auto run = [&](int blocks, bool serve = true) {
        const auto more = player.run(blocks, serve);
        out.insert(out.end(), more.begin(), more.end());
        expected += blocks * kBlockFrames;
        return peak(more, more.size() - kBlockFrames);
    };
    int restarts = song.restarts;
    for (const int beats : {64, -32})
    {
        CAPTURE(beats);
        d.jumpBeats(beats);
        expected += beats * kBeat;
        CHECK(run(200, false) == 0.0f); // the stick takes 0.3 s
        CHECK(d.state().waiting);
        CHECK(std::abs(place() - expected) <= 1.0);
        CHECK(run(50) > 0.4f);
        CHECK_FALSE(d.state().waiting);
        CHECK(std::abs(place() - expected) <= 1.0);
        CHECK(song.restarts == ++restarts);
    }
    CHECK(worstStep(out) < 0.02f); // it faded out and in

    // Again before it is there: both count.
    d.jumpBeats(32);
    run(2, false);
    d.jumpBeats(8);
    expected += 40 * kBeat;
    run(60, false);
    run(50);
    CHECK_FALSE(d.state().waiting);
    CHECK(std::abs(place() - expected) <= 1.0);

    // A stick so slow that the song has gone further than the ring is long: it still comes back.
    d.jumpBeats(-32);
    expected -= 32 * kBeat;
    run(2500, false);
    CHECK(d.state().waiting);
    run(200);
    CHECK_FALSE(d.state().waiting);
    CHECK(std::abs(place() - expected) <= 1.0);

    // Another place asked for meanwhile is played from there, and a paused song waits where it was put.
    d.jumpBeats(32);
    run(20, false);
    d.seek(100000);
    player.run(30, false);
    CHECK(place() == 100000);
    player.run(50);
    CHECK(place() == 100000 + 50 * kBlockFrames);
    d.setPlaying(false);
    player.run(10);
    expected = place() + 64 * kBeat;
    d.jumpBeats(64);
    player.run(30, false);
    player.run(30);
    CHECK_FALSE(d.state().playing);
    CHECK(std::abs(place() - expected) <= 1.0);
}

TEST_CASE("deck: with SYNC a jump by beats stays where the song is beside the beat", "[engine][deck][driftmix][beat-jump]")
{
    const int bits = GENERATE(16, 21); // the place jumped to is decoded, or not
    CAPTURE(bits);
    Song song(6000000, 44100, tone(200), bits);
    const dsp::BeatGrid grid {22050.5, 5000};
    song.grid->publish(grid);
    Player player(song);
    auto& d = *song.deck;
    player.ctx.bpm = 124;
    player.ctx.playing = true;
    d.setSync(true);
    d.setNudge(true);
    player.run(10);
    d.setPlaying(true);
    player.run(1500);
    const auto offNow = [&] { return off(player, grid, player.ctx.ppqStart); };
    REQUIRE(std::abs(offNow()) < 0.003);
    for (const bool nudged : {false, true})
    {
        CAPTURE(nudged);
        if (nudged)
        {
            d.grab(true);
            for (int i = 1; i <= 600; ++i)
            {
                d.drag(0.04 * grid.beat * 16 * i / 600);
                player.run(1);
            }
            player.run(300);
            d.grab(false);
            player.run(3000);
            REQUIRE(offNow() > 0.03);
        }
        for (const int beats : {16, -8, 1})
        {
            CAPTURE(beats);
            const auto from = grid.beatsAt(static_cast<double>(d.state().position));
            const auto began = player.ctx.ppqStart;
            const auto beside = offNow();
            d.jumpBeats(beats);
            player.run(30, false);
            player.run(170);
            CHECK_FALSE(d.state().waiting);
            CHECK(std::abs(offNow() - beside) < 0.001);
            CHECK(grid.beatsAt(static_cast<double>(d.state().position)) - from ==
                  Catch::Approx(beats + player.ctx.ppqStart - began).margin(0.001));
        }
    }
}

TEST_CASE("deck: a synced hot cue starts once, on the beat, whenever its pad is hit", "[engine][deck][cuecache][sync]")
{
    const dsp::BeatGrid grid {22050, 0}; // 120 BPM
    for (const double beat : {8.0, 8.2, 8.45, 8.55, 8.7, 8.85, 8.92, 8.95, 8.985})
    {
        CAPTURE(beat);
        Song song(2000000, 44100, [](std::int64_t) { return 0.25; }, 16, std::make_shared<dsp::CueCache>());
        song.grid->publish(grid);
        song.hotCue(0, 22050 * 40);
        Player player(song);
        player.ctx.bpm = 120;
        player.ctx.playing = true;
        player.ctx.ppqStart = beat;
        song.deck->setSync(true);
        song.deck->setQuantize(false);
        (void) player.run(1, false);
        song.deck->hotCue(0);
        auto out = player.run(20, false); // the stick takes 29 ms
        const auto place = song.deck->state().position;
        const auto rest = slowly(player, 400, 1024);
        out.insert(out.end(), rest.begin(), rest.end());
        const auto first = std::find_if(out.begin(), out.end(), [](float v) { return v != 0.0f; });
        REQUIRE(out.end() - first > 20000);
        CHECK(std::all_of(first + DeckSource::kFadeFrames, out.end(), [](float v) { return v > 0.24f; }));
        if (beat < 8.3 || beat > 8.9) // what is kept of the cue has that place and enough after it, or it is close
            CHECK(first - out.begin() < kBlockFrames);
        if (beat > 8.9) // a little early: from the cue itself, and pulled in from there
        {
            CHECK(std::abs(place - (22050 * 40 + 20 * kBlockFrames)) < 32);
            (void) player.run(6000);
        }
        CHECK(std::abs(off(player, grid, player.ctx.ppqStart)) < 0.02);
    }
}

TEST_CASE("deck: two cached hot cues close together play as one piece", "[engine][deck][cuecache]")
{
    constexpr std::int64_t kCue = 50000;
    for (const int apart : {500, 4000, 10007})
    {
        CAPTURE(apart);
        Song song(400000, 44100, tone(440), 15, std::make_shared<dsp::CueCache>());
        song.hotCue(0, kCue);
        song.hotCue(1, kCue + apart);
        Player player(song);
        song.deck->setQuantize(false);
        song.deck->hotCue(1);
        const auto out = player.run((dsp::CueCache::kSlotFrames - 400) / kBlockFrames, false); // both slots end on the way
        CHECK_FALSE(song.window->ready());
        CHECK(peak(out, 200) > 0.49f);
        CHECK(worstStep(out) < 0.05f);
    }
}

TEST_CASE("deck: a slip return the decoder has to fetch fades, and the song comes back on time", "[engine][deck][loop]")
{
    using A = base::LoopAction;
    Song song(3000000, 44100, tone(200), 16); // 65536 frames: a loop or a cue is soon out of its reach
    Player player(song);
    auto& d = *song.deck;
    song.grid->publish({22050, 0});
    d.setHotCue(3, 2000000);
    d.loop(A::Slip);
    d.setPlaying(true);
    std::vector<float> all;
    std::int64_t blocks = 0;
    const auto run = [&](int n, bool serve = true) {
        const auto out = player.run(n, serve);
        all.insert(all.end(), out.begin(), out.end());
        blocks += n;
        return out;
    };
    const auto comesBack = [&] {
        const auto gone = run(30, false); // … the stick takes its time
        CHECK(std::abs(gone[0]) > 0.0f); // it fades, no cut
        CHECK(d.state().playing);
        CHECK(d.state().waiting);
        CHECK(d.state().loop.returning == -1);
        CHECK(std::abs(d.state().position - blocks * kBlockFrames) <= 1); // and is seen to go on
        run(30);
        CHECK_FALSE(d.state().waiting);
        CHECK(std::abs(d.state().position - blocks * kBlockFrames) <= 1);
        CHECK(peak(run(10)) > 0.45f);
    };
    run(700);
    player.hold(3, true);
    run(1500);
    REQUIRE(d.state().position > 2000000);
    player.hold(3, false);
    comesBack();
    d.loop(A::Auto, 8);
    run(2500); // the song is far ahead of the loop by now
    REQUIRE(d.state().loop.active);
    d.loop(A::Reloop);
    comesBack();
    d.loop(A::Reloop); // the loop is gone from the window: it starts from its beginning
    run(20, false);
    run(40);
    CHECK(d.state().loop.active);
    CHECK_FALSE(d.state().waiting);
    CHECK(d.state().position >= d.state().loop.in);
    CHECK(d.state().position < d.state().loop.out);
    CHECK(worstStep(all) < 0.05f);

    // Paused, it is just there.
    d.setPlaying(false);
    run(20);
    d.loop(A::Reloop);
    run(20);
    CHECK_FALSE(d.state().playing);
    CHECK(peak(run(5)) == 0.0f);
}

TEST_CASE("deck: a jump by beats the decoder has to fetch still lands on the beat", "[engine][deck][loop]")
{
    constexpr double kBeat = 22050.5;
    Song song(3000000, 44100, tone(200), 16);
    Player player(song);
    song.grid->publish({kBeat, 0});
    auto& d = *song.deck;
    d.setPlaying(true);
    auto out = player.run(8000);
    double expected = 8000.0 * kBlockFrames;
    for (const int beats : {-16, 16, -4})
    {
        CAPTURE(beats);
        d.jumpBeats(beats);
        for (const bool served : {false, true})
        {
            const auto more = player.run(40, served);
            out.insert(out.end(), more.begin(), more.end());
        }
        expected += beats * kBeat + 80 * kBlockFrames;
        CHECK_FALSE(d.state().waiting);
        CHECK(std::abs(static_cast<double>(d.state().position) - expected) <= 1.0);
    }
    CHECK(worstStep(out) < 0.05f);
}

TEST_CASE("deck: with SYNC a hot cue held in SLIP lands on the beat, and so does the song's return",
          "[engine][deck][loop][sync]")
{
    const dsp::BeatGrid grid {22050, 0};
    for (const bool slip : {false, true})
        for (const std::int64_t cue : {std::int64_t {22050} * 20, std::int64_t {22050} * 90}) // near, and to be fetched
        {
            CAPTURE(slip, cue);
            Song song(4000000, 44100, tone(200), 17);
            Player player(song);
            song.grid->publish(grid);
            auto& d = *song.deck;
            d.setHotCue(2, cue);
            d.setSync(true);
            player.ctx.bpm = 126;
            player.ctx.playing = true;
            player.ctx.ppqStart = 3.9;
            if (slip)
                d.loop(base::LoopAction::Slip);
            d.setPlaying(true);
            player.run(600);
            REQUIRE(std::abs(off(player, grid, player.ctx.ppqStart)) < 0.005);
            while (std::abs(std::remainder(player.ctx.ppqStart - 0.18, 1.0)) > 0.002)
                player.run(1); // pressed late, by more than SYNC would pull in
            player.hold(2, true);
            auto out = player.run(90);
            CHECK(std::abs(d.state().position - cue) < 22050 + 90 * 70);
            CHECK(std::abs(off(player, grid, player.ctx.ppqStart)) < 0.005);
            CHECK((d.state().loop.returning >= 0) == slip);
            const auto held = player.run(300);
            CHECK(std::abs(off(player, grid, player.ctx.ppqStart)) < 0.005);
            CHECK(peak(held) > 0.45f);
            player.ctx.ppqStart += 0.3; // somebody moves DriftOS's beats meanwhile
            player.run(60);
            CHECK(std::abs(off(player, grid, player.ctx.ppqStart)) < 0.005);
            player.hold(2, false);
            out = player.run(120);
            CHECK(std::abs(off(player, grid, player.ctx.ppqStart)) < 0.005);
            CHECK(worstStep(out) < 0.05f);
        }
}

TEST_CASE("deck: with SYNC a loop set by hand on the beat stays on it", "[engine][deck][loop][sync]")
{
    using A = base::LoopAction;
    dsp::BeatGrid grid {22050.4, 700};
    Song song(4000000, 44100, tone(200), 19);
    Player player(song);
    song.grid->publish(grid);
    auto& d = *song.deck;
    d.setSync(true);
    player.ctx.bpm = 123;
    player.ctx.playing = true;
    player.ctx.ppqStart = 11.4;
    d.setPlaying(true);
    player.run(900);
    d.loop(A::In);
    player.run(1300); // two beats, and some
    d.loop(A::Out);
    player.run(10);
    auto loop = d.state().loop;
    REQUIRE(loop.active);
    const auto beats = std::round(static_cast<double>(loop.out - loop.in) / grid.beat);
    CHECK(std::abs(static_cast<double>(loop.out - loop.in) - beats * grid.beat) <= 1.0);
    player.run(9000);
    CHECK(std::abs(off(player, grid, player.ctx.ppqStart)) < 0.005);
    d.loop(A::Reloop);
    player.run(217);
    d.loop(A::Reloop); // anywhere in the beat
    player.run(100);
    CHECK(d.state().loop.active);
    CHECK(std::abs(off(player, grid, player.ctx.ppqStart)) < 0.005);
    player.ctx.ppqStart += 0.31;
    player.run(80);
    CHECK(std::abs(off(player, grid, player.ctx.ppqStart)) < 0.005);
    d.loop(A::Half);
    player.run(500);
    loop = d.state().loop;
    CHECK(std::abs(static_cast<double>(loop.out - loop.in) - 0.5 * beats * grid.beat) <= 1.0);
    // The grid is refined: it keeps its beats.
    grid.beat = 22061.0;
    song.grid->publish(grid);
    player.run(500);
    loop = d.state().loop;
    CHECK(std::abs(static_cast<double>(loop.out - loop.in) - 0.5 * beats * grid.beat) <= 1.0);
    CHECK(std::abs(off(player, grid, player.ctx.ppqStart)) < 0.005);

    // Marks off the beat are a loop of that length and no other: it goes its own way.
    d.loop(A::Reloop);
    d.setQuantize(false);
    player.run(33);
    d.loop(A::In);
    player.run(250);
    d.loop(A::Out);
    player.run(3000);
    loop = d.state().loop;
    CHECK(loop.active);
    CHECK(static_cast<double>(loop.out - loop.in) == Catch::Approx(250 * kBlockFrames * 123 / 120.0).epsilon(0.02));
}

TEST_CASE("deck: SLIP's song goes on while its loop is paused, and PLAY starts a song that ended meanwhile",
          "[engine][deck][loop]")
{
    using A = base::LoopAction;
    Song song(400000, 44100, tone(200), 19);
    Player player(song);
    song.grid->publish({22050, 0});
    auto& d = *song.deck;
    d.loop(A::Slip);
    d.setPlaying(true);
    player.run(400);
    d.loop(A::Auto, 8);
    player.run(500);
    d.setPlaying(false);
    player.run(300);
    CHECK(d.state().loop.returning == 1200 * kBlockFrames);
    d.setPlaying(true);
    player.run(500);
    CHECK(d.state().loop.active); // the loop goes on where it was
    CHECK(d.state().position < d.state().loop.out);
    d.loop(A::Reloop);
    player.run(1);
    CHECK(d.state().position == 1701 * kBlockFrames);

    d.setPlaying(false);
    player.run(6000); // beyond the end
    d.setPlaying(true);
    player.run(20);
    CHECK(d.state().playing);
    CHECK(d.state().position == 20 * kBlockFrames);
    CHECK(peak(player.run(5)) > 0.45f);
}

TEST_CASE("deck: a hot cue held to the file's end does not stop SLIP's song", "[engine][deck][loop]")
{
    Song song(400000, 44100, tone(200), 19);
    Player player(song);
    auto& d = *song.deck;
    d.setHotCue(1, 395000);
    d.loop(base::LoopAction::Slip);
    d.setPlaying(true);
    player.run(100);
    player.hold(1, true);
    player.run(200);
    CHECK_FALSE(d.state().playing);
    player.hold(1, false);
    player.run(10);
    CHECK(d.state().playing);
    CHECK(d.state().position == 310 * kBlockFrames);
    CHECK(peak(player.run(10)) > 0.45f);
}

TEST_CASE("deck: leaving a loop whose song has ended meanwhile is no cut", "[engine][deck][loop]")
{
    using A = base::LoopAction;
    Song song(150000, 44100, tone(200), 19);
    Player player(song);
    song.grid->publish({22050, 0});
    auto& d = *song.deck;
    d.loop(A::Slip);
    d.setPlaying(true);
    auto out = player.run(400);
    d.loop(A::Auto, 8);
    for (const int n : {4000, 0, 30})
    {
        const auto more = player.run(n);
        out.insert(out.end(), more.begin(), more.end());
        if (n == 0)
            d.loop(A::Reloop);
    }
    CHECK_FALSE(d.state().playing);
    CHECK(d.state().position == song.frames);
    CHECK(worstStep(out) < 0.05f);
    d.setPlaying(true);
    player.run(10);
    CHECK(d.state().position == 10 * kBlockFrames);
}

TEST_CASE("deck: LOOP IN right after a jump marks a place the decoder has", "[engine][deck][loop]")
{
    using A = base::LoopAction;
    Song song(4000000, 44100, tone(200), 19);
    Player player(song);
    song.grid->publish({22050, 0});
    auto& d = *song.deck;
    d.setPlaying(true);
    player.run(100);
    d.seek(22050 * 60 + 5000); // the beat is just behind it, and was never decoded
    player.run(10);
    REQUIRE(song.restarts == 2);
    d.loop(A::In);
    player.run(700);
    d.loop(A::Out);
    const auto out = player.run(2000);
    const auto s = d.state();
    REQUIRE(s.loop.active);
    CHECK(s.loop.in % 22050 == 0);
    CHECK(song.restarts == 2);
    CHECK_FALSE(s.waiting);
    CHECK(peak(out, out.size() - 400) > 0.45f);
    CHECK(worstStep(out) < 0.05f);
}

TEST_CASE("deck: a loop in another key has no click and no hole", "[engine][deck][loop][key]")
{
    using A = base::LoopAction;
    Song song(4000000, 44100, tone(200), 19);
    Player player(song);
    song.grid->publish({22000, 0}); // whole waves in a beat are not to be had at 200 Hz: the seam is a real one
    auto& d = *song.deck;
    player.pad(engine::notes::DeckPad::Key, 5);
    d.setPlaying(true);
    player.run(600);
    for (const int eighths : {8, 2, 1})
    {
        CAPTURE(eighths);
        d.loop(A::Auto, eighths);
        const auto out = player.run(3000);
        CHECK(d.state().loop.active);
        CHECK(worstStep(out) < 0.09f);
        for (std::size_t i = 0; i + 1024 <= out.size(); i += 1024)
        {
            float most = 0.0f;
            for (std::size_t k = i; k < i + 1024; ++k)
                most = std::max(most, std::fabs(out[k]));
            REQUIRE(most > 0.25f);
        }
    }
}

TEST_CASE("deck: with SYNC a loop whose beginning is no longer decoded starts once, on the beat",
          "[engine][deck][loop][sync]")
{
    const double bpm = GENERATE(90.0, 128.0);
    const dsp::BeatGrid grid {60.0 * 44100 / bpm, 300};
    for (int k = 0; k < 16; ++k)
    {
        CAPTURE(bpm, k);
        Song song(4000000, 44100, [](std::int64_t) { return 0.25; }, 18);
        song.grid->publish(grid);
        Player player(song);
        player.ctx.bpm = bpm;
        player.ctx.playing = true;
        auto& d = *song.deck;
        d.setSync(true);
        d.setPlaying(true);
        (void) player.run(300);
        d.loop(base::LoopAction::Auto, 32);
        (void) player.run(40);
        d.loop(base::LoopAction::Reloop); // out of it, and far away
        (void) player.run(1);
        d.seek(3000000);
        (void) player.run(400 + 11 * k); // anywhere in the beat
        d.loop(base::LoopAction::Reloop);
        auto out = player.run(7, false); // the stick takes 10 ms …
        const auto rest = slowly(player, 3000, 20 * kBlockFrames); // … and decodes twenty times as fast as it plays
        out.insert(out.end(), rest.begin(), rest.end());
        CHECK(d.state().loop.active);
        CHECK(std::abs(off(player, grid, player.ctx.ppqStart)) < 0.02);
        const auto silent = std::find(out.begin(), out.end(), 0.0f);
        const auto first = std::find_if(silent, out.end(), [](float v) { return v != 0.0f; });
        REQUIRE(first != out.end());
        CHECK(first - silent < 44100); // soon
        CHECK(std::all_of(first + DeckSource::kFadeFrames, out.end(), [](float v) { return v > 0.24f; })); // for good
    }
}

TEST_CASE("deck: a song that runs on while a slow stick seeks is caught up with", "[engine][deck][loop]")
{
    const dsp::BeatGrid grid {22050, 0};
    Song song(8000000, 44100, [](std::int64_t) { return 0.25; }, 19);
    song.grid->publish(grid);
    Player player(song);
    auto& d = *song.deck;
    d.setPlaying(true);
    (void) player.run(100);
    d.jumpBeats(200);
    (void) player.run(700, false); // a second
    std::int64_t margin = 0;
    for (int b = 0; b < 400 && d.state().waiting; ++b)
    {
        margin = song.window->playableAhead(); // what the streamer goes by (SongFeed::urgent)
        CHECK(margin < 44100);
        (void) slowly(player, 1, 4 * kBlockFrames);
    }
    CHECK_FALSE(d.state().waiting);
    CHECK(margin < 22050); // it counts from where the song is by now
}

TEST_CASE("deck: LOOP OUT on the last beat of a file that is cut to length", "[engine][deck][loop]")
{
    const dsp::BeatGrid grid {22050.4, 0};
    Song song(static_cast<std::int64_t>(64 * grid.beat), 44100, tone(200), 19); // a fraction short of 64 beats
    song.grid->publish(grid);
    Player player(song);
    auto& d = *song.deck;
    d.seek(static_cast<std::int64_t>(60 * grid.beat) + 20);
    d.setPlaying(true);
    (void) player.run(10);
    d.loop(base::LoopAction::In);
    (void) player.run(static_cast<int>(3.8 * grid.beat / kBlockFrames));
    d.loop(base::LoopAction::Out);
    (void) player.run(4);
    CHECK(d.state().loop.error == base::LoopError::None);
    CHECK(d.state().loop.active);
    CHECK(d.state().loop.out == song.frames);
    (void) player.run(2000);
    CHECK(d.state().playing);
}

TEST_CASE("deck: SHIFT and its pad stop a song that is still on its way, SLIP's too", "[engine][deck][loop]")
{
    Song song(4000000, 44100, tone(200), 18);
    song.grid->publish({22050, 0});
    Player player(song);
    auto& d = *song.deck;
    const auto choke = [&] {
        engine::notes::NoteEvent e;
        e.kind = engine::notes::NoteKind::Choke;
        e.pad = 2;
        d.push(e);
    };
    d.setPlaying(true);
    (void) player.run(100);
    d.jumpBeats(100);
    (void) player.run(50, false);
    choke();
    (void) player.run(1, false);
    const auto place = d.state().position;
    (void) player.run(50, false);
    CHECK(d.state().position == place);
    (void) player.run(50);
    CHECK_FALSE(d.state().playing);
    CHECK(d.state().position == place);

    d.loop(base::LoopAction::Slip);
    d.setHotCue(1, 500000);
    d.setPlaying(true);
    (void) player.run(50);
    player.hold(1, true);
    (void) player.run(50);
    choke();
    (void) player.run(50);
    player.hold(1, false);
    (void) player.run(50);
    CHECK_FALSE(d.state().playing);
}

TEST_CASE("deck: a finger on a loop in SLIP takes the song where it is heard, and lets it go where it would be",
          "[engine][deck][loop][scratch]")
{
    Song song(8000000, 44100, tone(200), 18);
    song.grid->publish({22050, 0});
    Player player(song);
    auto& d = *song.deck;
    d.loop(base::LoopAction::Slip);
    d.setPlaying(true);
    (void) player.run(400);
    d.loop(base::LoopAction::Auto, 8);
    (void) player.run(4000); // its song is far beyond what is decoded
    const auto s = d.state();
    REQUIRE(s.loop.returning > song.window->end());
    d.grab(true);
    const auto out = player.run(4);
    CHECK(worstStep(out) < 0.05f);
    CHECK(d.state().held);
    CHECK(d.state().position >= s.loop.in);
    CHECK(d.state().position < s.loop.out + 4 * kBlockFrames);
    (void) player.run(100);
    d.grab(false);
    (void) player.run(400);
    CHECK(d.state().position == 4904 * kBlockFrames);
    CHECK(d.state().loop.returning == -1);
}

TEST_CASE("deck: with SYNC a kept hot cue held in SLIP starts once, on the beat", "[engine][deck][cuecache][loop][sync]")
{
    const dsp::BeatGrid grid {22050, 0};
    for (int k = 0; k < 24; ++k)
    {
        CAPTURE(k);
        Song song(4000000, 44100, [](std::int64_t) { return 0.25; }, 17, std::make_shared<dsp::CueCache>());
        song.grid->publish(grid);
        song.hotCue(0, 22050 * 100);
        Player player(song);
        player.ctx.bpm = 120;
        player.ctx.playing = true;
        auto& d = *song.deck;
        d.setSync(true);
        d.loop(base::LoopAction::Slip);
        d.setPlaying(true);
        (void) player.run(300 + 15 * k);
        player.hold(0, true);
        auto out = player.run(20, false); // the stick takes 29 ms
        const auto rest = slowly(player, 1200, 1024);
        out.insert(out.end(), rest.begin(), rest.end());
        const auto silent = std::find(out.begin(), out.end(), 0.0f);
        const auto first = std::find_if(silent, out.end(), [](float v) { return v != 0.0f; });
        REQUIRE(out.end() - first > 44100);
        CHECK(first - silent < 22050);
        CHECK(std::all_of(first + DeckSource::kFadeFrames, out.end(), [](float v) { return v > 0.24f; }));
        CHECK(std::abs(off(player, grid, player.ctx.ppqStart)) < 0.05); // (close to it, it is pulled in)
        CHECK(d.state().position > 22050 * 99);
        const auto away = d.state().loop.returning;
        player.hold(0, false);
        (void) slowly(player, 800, 20 * kBlockFrames);
        CHECK(std::abs(d.state().position - (away + 800 * kBlockFrames)) < 64);
        CHECK(std::abs(off(player, grid, player.ctx.ppqStart)) < 0.02);
    }
}

TEST_CASE("deck: a loop far ahead of the song starts as soon as the stick has it", "[engine][deck][loop]")
{
    Song song(8000000, 44100, [](std::int64_t) { return 0.25; }, 18);
    song.grid->publish({22050, 0});
    Player player(song);
    auto& d = *song.deck;
    const bool sync = GENERATE(false, true);
    d.setSync(sync);
    player.ctx.bpm = 120;
    d.seek(22050 * 200);
    d.setPlaying(true);
    (void) player.run(300);
    d.loop(base::LoopAction::Auto, 32);
    (void) player.run(50);
    d.loop(base::LoopAction::Reloop);
    (void) player.run(1);
    d.seek(0);
    (void) player.run(300);
    d.loop(base::LoopAction::Reloop);
    (void) player.run(7, false);
    (void) slowly(player, 500, 20 * kBlockFrames); // 0.7 s
    CHECK(d.state().loop.active);
    CHECK_FALSE(d.state().waiting);
    CHECK(peak(slowly(player, 10, 20 * kBlockFrames)) > 0.24f);
}

TEST_CASE("deck: a loop at the end of a file that is cut to length keeps its beats when the grid is refined",
          "[engine][deck][loop][sync]")
{
    Song song(static_cast<std::int64_t>(64 * 22050.4), 44100, tone(200), 19);
    song.grid->publish({22050, 0});
    Player player(song);
    auto& d = *song.deck;
    d.seek(22050 * 60);
    d.setPlaying(true);
    (void) player.run(10);
    d.loop(base::LoopAction::Auto, 32);
    (void) player.run(10);
    REQUIRE(d.state().loop.active);
    const auto first = d.state().loop.in;
    song.grid->publish({(static_cast<double>(song.frames - first) + 0.6) / 4, static_cast<double>(first)});
    (void) player.run(10);
    CHECK(d.state().loop.error == base::LoopError::None);
    CHECK(d.state().loop.out == song.frames);
    d.loop(base::LoopAction::Half); // still so many beats
    (void) player.run(10);
    CHECK(std::abs(d.state().loop.out - d.state().loop.in - (song.frames - first) / 2) <= 1);
}

TEST_CASE("deck: immediate PLAY keeps time through the end of a slipping loop", "[deck][sync][loop]")
{
    Song song(44100, 44100, tone(300), 18);
    Player player(song);
    auto& deck = *song.deck;
    song.grid->publish({22050, 0});
    deck.loop(base::LoopAction::Slip);
    deck.loop(base::LoopAction::Auto, 16);
    player.run(10);
    deck.setPlaying(true);
    player.run(1000);
    deck.loop(base::LoopAction::Reloop);
    player.run(1);
    REQUIRE_FALSE(deck.state().playing);
    deck.setPlaying(true);
    const auto out = player.run(10);
    CHECK(deck.state().position == 10 * kBlockFrames);
    CHECK(worstStep(out) < 0.05f);
    CHECK(peak(out) > 0.4f);
}

TEST_CASE("deck: key commands keep their octave and respect the panel range", "[deck][key]")
{
    Song song(44100, 44100, tone(300), 18);
    Player player(song);
    for (const int key : {-99, -27, -15, -12, 0, 12, 14, 15, 28, 99})
    {
        song.deck->setKey(key);
        player.run(1);
        auto expected = key;
        while (expected > base::kDeckKeyRange)
            expected -= 12;
        while (expected < -base::kDeckKeyRange)
            expected += 12;
        CHECK(song.deck->state().key == expected);
    }
}
