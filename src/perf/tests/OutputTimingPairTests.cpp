#include <cstdio>

#include "perf/OutputTimingPair.hpp"

using hyprimate::perf::OutputTimingPair;
using Result = OutputTimingPair::Result;

namespace {
    int failures = 0;
#define CHECK(expression)                                                         \
    do {                                                                          \
        if (!(expression)) {                                                      \
            std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expression); \
            ++failures;                                                           \
        }                                                                         \
    } while (false)
}  // namespace

int main() {
    OutputTimingPair pair;
    CHECK(pair.post(11, 1) == Result::Empty);

    // A later preempts an unfinished start: the old monitor cannot complete it.
    pair.start(11, 1);
    CHECK(pair.preempt());
    CHECK(pair.post(11, 1) == Result::Empty);
    pair.start(12, 1);
    CHECK(pair.begin(11, 1, true) == Result::NonNormal);
    CHECK(pair.post(12, 1) == Result::Empty);

    pair.start(11, 1);
    CHECK(pair.post(11, 1) == Result::Unmatched);  // No normal begin.
    CHECK(pair.begin(11, 1, true) == Result::Empty);
    pair.start(11, 1);
    CHECK(pair.begin(11, 1, false) == Result::NonNormal);
    CHECK(pair.post(11, 1) == Result::Empty);

    pair.start(11, 1);
    CHECK(pair.begin(11, 1, true) == Result::Ready);
    CHECK(pair.post(12, 1) == Result::Unmatched);
    CHECK(pair.post(11, 1) == Result::Empty);

    pair.start(11, 1);
    CHECK(pair.begin(11, 1, true) == Result::Ready);
    CHECK(pair.post(11, 3) == Result::Stale);  // Profiling reset changed generation.
    CHECK(pair.post(11, 1) == Result::Empty);
    pair.start(11, 1);
    pair.clear();  // Runtime profiling reset explicitly clears its pending interval.
    CHECK(pair.post(11, 3) == Result::Empty);

    pair.start(11, 3);
    CHECK(!pair.remove(12));
    CHECK(pair.begin(11, 3, true) == Result::Ready);
    CHECK(pair.remove(11));
    CHECK(pair.post(11, 3) == Result::Empty);

    pair.start(11, 3);
    CHECK(pair.begin(11, 3, true) == Result::Ready);
    CHECK(pair.post(11, 3) == Result::Ready);
    CHECK(pair.finish(false) == Result::Context);
    CHECK(pair.finish(true) == Result::Empty);

    pair.start(11, 3);
    CHECK(pair.begin(11, 3, true) == Result::Ready);
    CHECK(pair.post(11, 3) == Result::Ready);
    CHECK(pair.finish(true) == Result::Ready);
    CHECK(pair.post(11, 3) == Result::Empty);
    // Monitorless POST (id 0) is ignored: it neither completes nor clears
    // the pending interval, in either phase, regardless of session.
    CHECK(pair.post(0, 1) == Result::Ignored);
    CHECK(pair.post(11, 1) == Result::Empty);
    pair.start(11, 1);
    CHECK(pair.post(0, 1) == Result::Ignored);  // Before begin.
    CHECK(pair.post(0, 99) == Result::Ignored);  // Wrong session still ignored.
    CHECK(pair.begin(11, 1, true) == Result::Ready);
    CHECK(pair.post(0, 1) == Result::Ignored);
    CHECK(pair.monitor() == 11);
    CHECK(pair.post(11, 1) == Result::Ready);  // The one real interval completes.
    CHECK(pair.finish(true) == Result::Ready);
    // A real mismatched monitor still reports Unmatched and clears, even
    // after an intervening monitorless POST.
    pair.start(11, 1);
    CHECK(pair.begin(11, 1, true) == Result::Ready);
    CHECK(pair.post(0, 1) == Result::Ignored);
    CHECK(pair.post(12, 1) == Result::Unmatched);
    CHECK(pair.post(11, 1) == Result::Empty);
    return failures ? 1 : 0;
}
