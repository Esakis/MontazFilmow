#include <QTest>

#include <cstdint>
#include <limits>
#include <stdexcept>

#include "core/Time.h"

using namespace montaz::core;

class TimeTest : public QObject {
    Q_OBJECT
private slots:
    void acceptance() {
        QCOMPARE(frameStartUs(30000, Rate(30000, 1001)), INT64_C(1001000000));
        QCOMPARE(sampleStartUs(48000), INT64_C(1000000));
        QCOMPARE(clipDurationUs(0, 5000000, Rate(1, 2)), INT64_C(10000000));
        QVERIFY_EXCEPTION_THROWN(Rate(1, 0), std::invalid_argument);
        QVERIFY_EXCEPTION_THROWN(static_cast<void>(clipDurationUs(0, std::numeric_limits<std::int64_t>::max(), Rate(1, 2))), std::overflow_error);
    }

    void frames_data() {
        QTest::addColumn<qint64>("index");
        QTest::addColumn<qint64>("num");
        QTest::addColumn<qint64>("den");
        QTest::addColumn<qint64>("expected");
        QTest::newRow("origin") << qint64(0) << qint64(30000) << qint64(1001) << qint64(0);
        QTest::newRow("30-first") << qint64(1) << qint64(30000) << qint64(1001) << qint64(33366);
        QTest::newRow("30-second") << qint64(2) << qint64(30000) << qint64(1001) << qint64(66733);
        QTest::newRow("30-before") << qint64(29999) << qint64(30000) << qint64(1001) << qint64(1000966633);
        QTest::newRow("30-after") << qint64(30001) << qint64(30000) << qint64(1001) << qint64(1001033366);
        QTest::newRow("60-first") << qint64(1) << qint64(60000) << qint64(1001) << qint64(16683);
        QTest::newRow("60-second") << qint64(2) << qint64(60000) << qint64(1001) << qint64(33366);
        QTest::newRow("60-before") << qint64(59999) << qint64(60000) << qint64(1001) << qint64(1000983316);
        QTest::newRow("60-boundary") << qint64(60000) << qint64(60000) << qint64(1001) << qint64(1001000000);
        QTest::newRow("60-after") << qint64(60001) << qint64(60000) << qint64(1001) << qint64(1001016683);
        QTest::newRow("60-no-drift") << qint64(1000000000) << qint64(60000) << qint64(1001) << qint64(16683333333333LL);
    }
    void frames() {
        QFETCH(qint64, index); QFETCH(qint64, num); QFETCH(qint64, den); QFETCH(qint64, expected);
        QCOMPARE(frameStartUs(index, Rate(num, den)), expected);
    }

    void samples_data() {
        QTest::addColumn<qint64>("index"); QTest::addColumn<qint64>("expected");
        QTest::newRow("zero") << qint64(0) << qint64(0);
        QTest::newRow("one") << qint64(1) << qint64(20);
        QTest::newRow("two") << qint64(2) << qint64(41);
        QTest::newRow("before-ms") << qint64(47) << qint64(979);
        QTest::newRow("ms") << qint64(48) << qint64(1000);
        QTest::newRow("before-second") << qint64(47999) << qint64(999979);
        QTest::newRow("after-second") << qint64(48001) << qint64(1000020);
        QTest::newRow("no-drift") << qint64(1000000000) << qint64(20833333333LL);
    }
    void samples() {
        QFETCH(qint64, index); QFETCH(qint64, expected);
        QCOMPARE(sampleStartUs(index), expected);
    }

    void rateAndClip() {
        const Rate rate(2, 4);
        QCOMPARE(rate.numerator(), INT64_C(1));
        QCOMPARE(rate.denominator(), INT64_C(2));
        QCOMPARE(clipDurationUs(10, 15, Rate(3, 2)), INT64_C(4));
        QCOMPARE(clipDurationUs(10, 15, Rate(2, 3)), INT64_C(8));
        QCOMPARE(clipDurationUs(0, 5000000, rate), clipDurationUs(0, 5000000, Rate(1, 2)));
        QCOMPARE(sourceTimeUs(100, 100, 10, 15, Rate(2, 3)), INT64_C(10));
        QCOMPARE(sourceTimeUs(101, 100, 10, 15, Rate(2, 3)), INT64_C(10));
        QCOMPARE(sourceTimeUs(102, 100, 10, 15, Rate(2, 3)), INT64_C(11));
        QCOMPARE(sourceTimeUs(103, 100, 10, 15, Rate(2, 3)), INT64_C(12));
        QCOMPARE(sourceTimeUs(107, 100, 10, 15, Rate(2, 3)), INT64_C(14));
        QVERIFY_EXCEPTION_THROWN(static_cast<void>(sourceTimeUs(99, 100, 10, 15, Rate(2, 3))), std::out_of_range);
        QVERIFY_EXCEPTION_THROWN(static_cast<void>(sourceTimeUs(108, 100, 10, 15, Rate(2, 3))), std::out_of_range);
    }

    void invalidArguments() {
        QVERIFY_EXCEPTION_THROWN(Rate(0, 1), std::invalid_argument);
        QVERIFY_EXCEPTION_THROWN(Rate(-1, 1), std::invalid_argument);
        QVERIFY_EXCEPTION_THROWN(Rate(1, -1), std::invalid_argument);
        QVERIFY_EXCEPTION_THROWN(static_cast<void>(frameStartUs(-1, Rate(30, 1))), std::invalid_argument);
        QVERIFY_EXCEPTION_THROWN(static_cast<void>(sampleStartUs(-1)), std::invalid_argument);
        QVERIFY_EXCEPTION_THROWN(static_cast<void>(frameIndexAtOrAfter(-1, Rate(30, 1))), std::invalid_argument);
        QVERIFY_EXCEPTION_THROWN(static_cast<void>(sampleIndexAtOrAfter(-1)), std::invalid_argument);
        QVERIFY_EXCEPTION_THROWN(static_cast<void>(clipDurationUs(-1, 5, Rate(1, 1))), std::invalid_argument);
        QVERIFY_EXCEPTION_THROWN(static_cast<void>(clipDurationUs(5, 5, Rate(1, 1))), std::invalid_argument);
        QVERIFY_EXCEPTION_THROWN(static_cast<void>(clipDurationUs(6, 5, Rate(1, 1))), std::invalid_argument);
        QVERIFY_EXCEPTION_THROWN(static_cast<void>(sourceTimeUs(-1, 0, 0, 5, Rate(1, 1))), std::invalid_argument);
    }

    void indexBoundaries() {
        QCOMPARE(frameIndexAtOrAfter(0, Rate(30000, 1001)), INT64_C(0));
        QCOMPARE(frameIndexAtOrAfter(1000999999, Rate(30000, 1001)), INT64_C(30000));
        QCOMPARE(frameIndexAtOrAfter(1001000000, Rate(30000, 1001)), INT64_C(30000));
        QCOMPARE(frameIndexAtOrAfter(1001000001, Rate(30000, 1001)), INT64_C(30001));
        QCOMPARE(sampleIndexAtOrAfter(999999), INT64_C(48000));
        QCOMPARE(sampleIndexAtOrAfter(1000000), INT64_C(48000));
        QCOMPARE(sampleIndexAtOrAfter(1000001), INT64_C(48001));
    }

    void preciseBoundariesAndAccumulation() {
        const PreciseTimeUs two30{66666, Submicrosecond(2, 3)};
        QCOMPARE(frameIndexAtOrAfter(two30, Rate(30, 1)), INT64_C(2));
        QCOMPARE(frameIndexAtOrAfter(PreciseTimeUs{66666, Submicrosecond(666666667, 1000000000)}, Rate(30, 1)), INT64_C(3));
        auto sum = addPreciseTime(two30, two30);
        QCOMPARE(sum.wholeUs, INT64_C(133333));
        QVERIFY(sum.fraction == Submicrosecond(1, 3));
        sum = addPreciseTime(sum, two30);
        QCOMPARE(sum.wholeUs, INT64_C(200000));
        QCOMPARE(sum.fraction.numerator(), std::uint32_t(0));
        QCOMPARE(frameIndexAtOrAfter(sum, Rate(30, 1)), INT64_C(6));

        const PreciseTimeUs fractional{66733, Submicrosecond(1, 3)};
        QCOMPARE(frameIndexAtOrAfter(fractional, Rate(30000, 1001)), INT64_C(2));
        QCOMPARE(frameIndexAtOrAfter(PreciseTimeUs{66733, Submicrosecond(333333334, 1000000000)}, Rate(30000, 1001)), INT64_C(3));
        const auto fractionalThree = addPreciseTime(addPreciseTime(fractional, fractional), fractional);
        QCOMPARE(fractionalThree.wholeUs, INT64_C(200200));
        QCOMPARE(fractionalThree.fraction.numerator(), std::uint32_t(0));
        QCOMPARE(frameIndexAtOrAfter(fractionalThree, Rate(30000, 1001)), INT64_C(6));

        const auto largeDenominator = addPreciseTime({0, Submicrosecond(1, UINT64_C(4294967295))},
            {0, Submicrosecond(UINT64_C(4294967294), UINT64_C(4294967295))});
        QCOMPARE(largeDenominator.wholeUs, INT64_C(1));
        QCOMPARE(largeDenominator.fraction.numerator(), std::uint32_t(0));
        QVERIFY_EXCEPTION_THROWN(static_cast<void>(addPreciseTime(
            {0, Submicrosecond(1, UINT64_C(4294967291))}, {0, Submicrosecond(1, UINT64_C(4294967279))})), std::overflow_error);
        QVERIFY_EXCEPTION_THROWN(static_cast<void>(addPreciseTime(
            {std::numeric_limits<std::int64_t>::max(), Submicrosecond(2, 3)}, {0, Submicrosecond(1, 3)})), std::overflow_error);
        QVERIFY_EXCEPTION_THROWN(static_cast<void>(addPreciseTime({-1, {}}, {0, {}})), std::invalid_argument);
        QVERIFY_EXCEPTION_THROWN(static_cast<void>(frameIndexAtOrAfter(PreciseTimeUs{-1, {}}, Rate(30, 1))), std::invalid_argument);
        QVERIFY_EXCEPTION_THROWN(static_cast<void>(frameIndexAtOrAfter(
            PreciseTimeUs{std::numeric_limits<std::int64_t>::max(), {}}, Rate(1000001, 1))), std::overflow_error);
        QVERIFY_EXCEPTION_THROWN(static_cast<void>(Submicrosecond(0, 0)), std::invalid_argument);
        QVERIFY_EXCEPTION_THROWN(static_cast<void>(Submicrosecond(1, 1)), std::invalid_argument);
    }

    void overflow() {
        const auto max = std::numeric_limits<std::int64_t>::max();
        const Rate nearOne(max, max - 1);
        // Independently calculated with Python arbitrary-precision integers.
        QCOMPARE(frameStartUs(1, nearOne), INT64_C(999999));
        QCOMPARE(frameStartUs(INT64_C(1234567890123), nearOne), INT64_C(1234567890122999999));
        QCOMPARE(frameStartUs(INT64_C(9223372036854), nearOne), INT64_C(9223372036853999999));
        QCOMPARE(frameIndexAtOrAfter(INT64_C(1000000), nearOne), INT64_C(2));
        QCOMPARE(frameIndexAtOrAfter(INT64_C(1234567890123456789), nearOne), INT64_C(1234567890124));
        QCOMPARE(frameIndexAtOrAfter(max, nearOne), INT64_C(9223372036855));
        QCOMPARE(frameStartUs(max, Rate(1000000, 1)), max);
        QCOMPARE(clipDurationUs(0, max, Rate(3, 2)), INT64_C(6148914691236517205));
        QCOMPARE(sourceTimeUs(INT64_C(4000000000000000000), 0, 0,
                              INT64_C(4000000000000000000), Rate(2, 3)),
                 INT64_C(2666666666666666666));
        QVERIFY_EXCEPTION_THROWN(static_cast<void>(frameStartUs(max, Rate(1, 1))), std::overflow_error);
        QVERIFY_EXCEPTION_THROWN(static_cast<void>(sourceTimeUs(max, max, 0, 1, Rate(1, 1))), std::overflow_error);
    }
};

QTEST_APPLESS_MAIN(TimeTest)
#include "tst_time.moc"
