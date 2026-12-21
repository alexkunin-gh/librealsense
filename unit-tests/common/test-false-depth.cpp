// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

//#cmake:dependencies realsense2

#include <unit-tests/catch.h>

#include <common/false-depth.h>

#include <cmath>
#include <vector>

using namespace rs2::false_depth;
using rs2::noise_density::depth_settings;

namespace {

const int W = 64, H = 48;

// A flat wall at 2 m
std::vector< uint16_t > wall( uint16_t z = 2000 )
{
    return std::vector< uint16_t >( W * H, z );
}

void put( std::vector< uint16_t > & img, int x0, int y0, int w, int h, uint16_t z )
{
    for( int y = y0; y < y0 + h; ++y )
        for( int x = x0; x < x0 + w; ++x )
            img[y * W + x] = z;
}

int count( const std::vector< uint8_t > & mask )
{
    int n = 0;
    for( auto m : mask )
        n += m != 0;
    return n;
}

// The D455 Default settings the search starts from (see test-noise-density.cpp)
depth_settings d455_default()
{
    depth_settings s = {};
    s.controls.plusIncrement = 10;
    s.controls.minusDecrement = 10;
    s.controls.deepSeaMedianThreshold = 500;
    s.controls.scoreThreshA = 1;
    s.controls.scoreThreshB = 2047;
    s.controls.deepSeaSecondPeakThreshold = 325;
    s.controls.deepSeaNeighborThreshold = 7;
    s.controls.lrAgreeThreshold = 24;
    s.rsm.diffThresh = 4.f;
    s.rsm.sloRauDiffThresh = 1.f;
    s.rsm.removeThresh = 63;
    s.spc = { 60, 342, 105, 190, 70, 130 };
    s.hdad = { 26.f, 800.f, 0 };
    return s;
}

// The five settings only, without the step toward High Accuracy
params steps_only( params p = {} )
{
    p.high_accuracy_step = 0.f;
    return p;
}

// Run a search against a scene given as a function of the settings; the step toward High Accuracy
// is tested on its own, so by default it is off
template< class Scene >
search run( const depth_settings & start, Scene scene, params p = steps_only() )
{
    search s( start, p );
    for( int guard = 0; ! s.done() && guard < 1000; ++guard )
        s.measured( scene( s.next() ) );
    REQUIRE( s.done() );
    return s;
}

}  // namespace


// ---- what counts as false depth in one frame

TEST_CASE( "a small island of depth is a speck, a large surface is not", "[false-depth]" )
{
    auto img = wall();
    put( img, 10, 10, 3, 3, 900 );  // 9 pixels floating in front of the wall
    std::vector< uint8_t > speck;
    mark_specks( img.data(), W, H, params{}, speck );
    CHECK( count( speck ) == 9 );
    CHECK( speck[11 * W + 11] );
    CHECK( ! speck[30 * W + 30] );
}

TEST_CASE( "a speck surrounded by holes is found too", "[false-depth]" )
{
    std::vector< uint16_t > img( W * H, 0 );
    put( img, 0, 0, W, 20, 2000 );  // a large surface
    put( img, 30, 35, 2, 2, 2000 );  // same depth, but cut off by holes
    std::vector< uint8_t > speck;
    mark_specks( img.data(), W, H, params{}, speck );
    CHECK( count( speck ) == 4 );
}

TEST_CASE( "a slanted surface is one region, not specks", "[false-depth]" )
{
    std::vector< uint16_t > img( W * H );
    for( int y = 0; y < H; ++y )
        for( int x = 0; x < W; ++x )
            img[y * W + x] = uint16_t( 1000 + 10 * x );  // 1% steps or less
    std::vector< uint8_t > speck;
    mark_specks( img.data(), W, H, params{}, speck );
    CHECK( count( speck ) == 0 );
}


// ---- what counts as false depth over a window of frames

TEST_CASE( "a still wall is all good fill", "[false-depth]" )
{
    window win( W, H );
    auto img = wall();
    for( int i = 0; i < 10; ++i )
        win.add( img.data() );
    auto s = win.result();
    CHECK( s.good == Approx( 1.f ) );
    CHECK( s.false_depth == 0.f );
    CHECK( ! win.moved() );
}

TEST_CASE( "flicker and specks are false depth, holes are neither", "[false-depth]" )
{
    window win( W, H );
    for( int i = 0; i < 10; ++i )
    {
        auto img = wall();
        put( img, 0, 0, W, 8, 0 );  // a hole: 8 rows, never valid
        if( i % 2 )
            put( img, 0, 8, W, 2, 0 );  // 2 rows that flicker
        put( img, 40, 30, 2, 2, 700 );  // 4 pixels of steady speck
        win.add( img.data() );
    }
    auto s = win.result();
    float const px = float( W * H );
    CHECK( s.false_depth == Approx( ( 2 * W + 4 ) / px ) );
    CHECK( s.good == Approx( ( ( H - 10 ) * W - 4 ) / px ) );
}

TEST_CASE( "a pixel that is a speck in a single frame is false depth", "[false-depth]" )
{
    // A steady wall, except that in one frame of 15 a 2x2 patch jumps off it
    window win( W, H );
    for( int i = 0; i < 15; ++i )
    {
        auto img = wall();
        if( i == 3 )
            put( img, 20, 20, 2, 2, 700 );
        win.add( img.data() );
    }
    auto s = win.result();
    float const px = float( W * H );
    CHECK( s.false_depth == Approx( 4 / px ) );
    CHECK( s.good == Approx( ( W * H - 4 ) / px ) );
}

TEST_CASE( "with an ROI only the pixels inside it count", "[false-depth]" )
{
    // ROI: x 16..48, y 12..36 (32 x 24 = 768 pixels). Flicker outside it, a hole and a speck inside.
    region r{ 16, 12, 48, 36 };
    window win( W, H, params{}, r );
    for( int i = 0; i < 15; ++i )
    {
        auto img = wall();
        if( i % 2 )
            put( img, 0, 0, W, 4, 0 );  // flicker, above the ROI
        put( img, 16, 12, 32, 2, 0 );   // a hole: the ROI's top 2 rows
        put( img, 30, 20, 2, 2, 700 );  // a speck, inside
        win.add( img.data() );
    }
    auto s = win.result();
    float const n = 32.f * 24.f;
    CHECK( s.false_depth == Approx( 4 / n ) );
    CHECK( s.good == Approx( ( n - 64 - 4 ) / n ) );
}

TEST_CASE( "a speck is found on the whole frame, so an island cut by the ROI edge is not one", "[false-depth]" )
{
    // A 10 x 10 patch in front of the wall, only 2 x 2 of it inside the ROI: a surface, not a speck
    region r{ 16, 12, 48, 36 };
    window win( W, H, params{}, r );
    for( int i = 0; i < 15; ++i )
    {
        auto img = wall();
        put( img, 8, 4, 10, 10, 700 );  // x 8..18, y 4..14: inside the ROI at x 16..18, y 12..14
        win.add( img.data() );
    }
    CHECK( win.result().false_depth == 0.f );
}

TEST_CASE( "an ROI past the frame is clipped, and an empty one means the whole frame", "[false-depth]" )
{
    window clipped( W, H, params{}, region{ -10, -10, W + 10, H / 2 } );
    window whole( W, H, params{}, region{} );
    for( int i = 0; i < 15; ++i )
    {
        auto img = wall();
        put( img, 0, H / 2, W, H / 2, 0 );  // the bottom half is a hole
        clipped.add( img.data() );
        whole.add( img.data() );
    }
    CHECK( clipped.result().good == Approx( 1.f ) );
    CHECK( whole.result().good == Approx( 0.5f ) );
}

TEST_CASE( "motion is judged inside the ROI", "[false-depth]" )
{
    // Everything outside the ROI moves; the ROI stays still
    region r{ 16, 12, 48, 36 };
    window win( W, H, params{}, r ), whole( W, H );
    for( int i = 0; i < 15; ++i )
    {
        auto img = wall( i < 7 ? 2000 : 2500 );
        put( img, 16, 12, 32, 24, 2000 );
        win.add( img.data() );
        whole.add( img.data() );
    }
    CHECK( ! win.moved() );
    CHECK( whole.moved() );
}

TEST_CASE( "a moved camera is detected", "[false-depth]" )
{
    window win( W, H );
    for( int i = 0; i < 15; ++i )
    {
        auto img = wall( i < 7 ? 2000 : 2500 );
        win.add( img.data() );
    }
    CHECK( win.moved() );
}

TEST_CASE( "range noise on a still scene is not motion", "[false-depth]" )
{
    // A far wall: a fifth of the pixels swing 3% either way frame to frame, so the first and the
    // last frame differ by 6% there; the averages over each half of the window do not
    window win( W, H );
    for( int f = 0; f < 15; ++f )
    {
        int const sign = f == 0 ? 1 : f == 14 ? -1 : ( f % 2 ? -1 : 1 );
        auto img = wall( 3500 );
        for( size_t i = 0; i < img.size(); i += 5 )
            img[i] = uint16_t( 3500 + sign * 105 );
        win.add( img.data() );
    }
    CHECK( ! win.moved() );
}

TEST_CASE( "a pixel with depth in only a few frames does not count toward motion", "[false-depth]" )
{
    // A quarter of the frame flickers between no depth and random depth: false depth, not motion
    window win( W, H );
    for( int f = 0; f < 15; ++f )
    {
        auto img = wall( 2000 );
        put( img, 0, 0, W, H / 4, 0 );
        if( f == 0 )
            put( img, 0, 0, W, H / 4, 900 );
        if( f == 14 )
            put( img, 0, 0, W, H / 4, 3000 );
        win.add( img.data() );
    }
    CHECK( ! win.moved() );
}


// ---- the search

TEST_CASE( "the first measurement is of the loaded preset", "[false-depth]" )
{
    auto start = d455_default();
    search s( start );
    CHECK( ! s.done() );
    CHECK( std::memcmp( &s.next(), &start, sizeof( start ) ) == 0 );
}

TEST_CASE( "a setting that removes false depth without fill loss is kept", "[false-depth]" )
{
    // second peak removes false depth for free; nothing else helps
    auto scene = []( const depth_settings & d ) {
        stats r;
        r.false_depth = 0.10f - 0.0001f * ( float( d.controls.deepSeaSecondPeakThreshold ) - 325.f );
        r.good = 0.80f;
        return r;
    };
    auto s = run( d455_default(), scene );
    CHECK( s.result().controls.deepSeaSecondPeakThreshold >= 897 );  // four steps of 143 toward 900
    CHECK( s.result().controls.deepSeaNeighborThreshold == 7 );
    CHECK( s.result().rsm.removeThresh == 63 );
    CHECK( s.result_stats().false_depth < s.baseline().false_depth );
}

TEST_CASE( "a setting that costs more than the fill budget (3%) is not used", "[false-depth]" )
{
    // neighbor removes the most false depth but eats fill; second peak removes less, for free
    auto scene = []( const depth_settings & d ) {
        stats r;
        float const nb = float( d.controls.deepSeaNeighborThreshold ) - 7.f;
        float const sp = float( d.controls.deepSeaSecondPeakThreshold ) - 325.f;
        r.false_depth = 0.10f - 0.0001f * nb - 0.00003f * sp;
        r.good = 0.80f - 0.0002f * nb;
        return r;
    };
    auto s = run( d455_default(), scene );
    CHECK( s.result_stats().good >= 0.97f * 0.80f );
    CHECK( s.result().controls.deepSeaSecondPeakThreshold >= 897 );  // four steps of 143 toward 900
    CHECK( s.result().controls.deepSeaNeighborThreshold < 100 );
}

TEST_CASE( "median is one of the settings, up to High Accuracy's 796", "[false-depth]" )
{
    // Only median removes false depth, for free
    auto scene = []( const depth_settings & d ) {
        stats r;
        r.false_depth = 0.10f - 0.0001f * ( float( d.controls.deepSeaMedianThreshold ) - 500.f );
        r.good = 0.80f;
        return r;
    };
    auto s = run( d455_default(), scene );
    CHECK( s.result().controls.deepSeaMedianThreshold == 796 );
    CHECK( s.result().controls.deepSeaSecondPeakThreshold == 325 );
}

TEST_CASE( "nothing changes when nothing helps", "[false-depth]" )
{
    auto scene = []( const depth_settings & ) {
        stats r;
        r.false_depth = 0.05f;
        r.good = 0.8f;
        return r;
    };
    auto start = d455_default();
    auto s = run( start, scene );
    CHECK( std::memcmp( &s.result(), &start, sizeof( start ) ) == 0 );
    CHECK( s.rounds() == 0 );
}

TEST_CASE( "the search never moves K1 on its own", "[false-depth]" )
{
    // K1 smooths the depth that is kept, which the measurement cannot judge: even a scene where it
    // alone would remove false depth leaves it at the loaded preset's
    auto scene = []( const depth_settings & d ) {
        stats r;
        r.false_depth = 0.10f - 0.0002f * ( float( d.spc.sloK1Penalty ) - 60.f );
        r.good = 0.80f;
        return r;
    };
    auto start = d455_default();
    auto s = run( start, scene );
    CHECK( s.result().controls.deepSeaSecondPeakThreshold == 325 );
    CHECK( std::memcmp( &s.result(), &start, sizeof( start ) ) == 0 );
}

TEST_CASE( "the search never loosens a setting", "[false-depth]" )
{
    auto start = d455_default();
    start.controls.deepSeaMedianThreshold = 900;    // past median's end
    start.controls.deepSeaNeighborThreshold = 700;  // past neighbor's end
    auto scene = []( const depth_settings & d ) {
        stats r;
        r.false_depth = 0.10f - 0.0001f * float( d.controls.deepSeaSecondPeakThreshold );
        r.good = 0.8f;
        return r;
    };
    auto s = run( start, scene );
    CHECK( s.result().controls.deepSeaMedianThreshold == 900 );
    CHECK( s.result().controls.deepSeaNeighborThreshold == 700 );
    CHECK( s.result().controls.deepSeaSecondPeakThreshold > 325 );
}

TEST_CASE( "the search ends within its rounds", "[false-depth]" )
{
    int measurements = 0;
    auto scene = [&]( const depth_settings & d ) {
        ++measurements;
        stats r;  // every setting helps a little, for free
        r.false_depth = 0.5f - 0.0001f * float( d.controls.deepSeaMedianThreshold + d.controls.deepSeaNeighborThreshold
                                               + d.controls.deepSeaSecondPeakThreshold + d.rsm.removeThresh )
                      + 0.001f * float( d.controls.lrAgreeThreshold );
        r.good = 0.8f;
        return r;
    };
    params p;  // with the step toward High Accuracy
    auto s = run( d455_default(), scene, p );
    CHECK( s.rounds() <= p.max_rounds );
    // the preset twice; each round a try per setting and toward High Accuracy, and at most as many
    // confirmations
    CHECK( measurements <= 2 + p.max_rounds * 2 * ( int( TUNED_COUNT ) + 1 ) );
}

TEST_CASE( "the fill budget is the user's: a larger one allows a step that costs more fill", "[false-depth]" )
{
    // Only neighbor helps, and its first step costs 4% of the fill
    auto scene = []( const depth_settings & d ) {
        stats r;
        float const nb = float( d.controls.deepSeaNeighborThreshold ) - 7.f;
        r.false_depth = 0.10f - 0.0001f * nb;
        r.good = 0.80f * ( 1.f - 0.04f * nb / 148.f );
        return r;
    };
    auto strict = run( d455_default(), scene );  // the default: 3%
    CHECK( strict.result().controls.deepSeaNeighborThreshold == 7 );

    params loose = steps_only();
    loose.fill_budget = 0.05f;
    auto s = run( d455_default(), scene, loose );
    CHECK( s.result().controls.deepSeaNeighborThreshold == 7 + 148 );
    CHECK( s.result_stats().good >= 0.95f * 0.80f );
}

// ---- noise: every kept step is measured twice

TEST_CASE( "the loaded preset is measured twice", "[false-depth]" )
{
    auto start = d455_default();
    search s( start, steps_only() );
    stats r;
    r.false_depth = 0.05f;
    r.good = 0.8f;
    s.measured( r );
    CHECK( ! s.done() );
    CHECK( std::memcmp( &s.next(), &start, sizeof( start ) ) == 0 );
}

TEST_CASE( "a step that only looked good once is not kept", "[false-depth]" )
{
    // second peak 468's first measurement is lucky; measured again, it removes nothing
    int sp_measurements = 0;
    auto scene = [&]( const depth_settings & d ) {
        stats r;
        r.good = 0.80f;
        r.false_depth = 0.10f;
        if( d.controls.deepSeaSecondPeakThreshold == 468 && ++sp_measurements == 1 )
            r.false_depth = 0.097f;
        return r;
    };
    auto start = d455_default();
    auto s = run( start, scene );
    CHECK( sp_measurements == 2 );
    CHECK( std::memcmp( &s.result(), &start, sizeof( start ) ) == 0 );
}

TEST_CASE( "when the best step does not hold up, the next best is tried", "[false-depth]" )
{
    // second peak 468 looks best once, then much worse; RSM remove 87 is steadily good
    int sp_measurements = 0;
    auto scene = [&]( const depth_settings & d ) {
        stats r;
        r.good = 0.80f;
        r.false_depth = 0.10f;
        if( d.controls.deepSeaSecondPeakThreshold == 468 && d.rsm.removeThresh == 63 )
            r.false_depth = ++sp_measurements == 1 ? 0.085f : 0.12f;  // together: worse than the preset
        if( d.rsm.removeThresh == 87 && d.controls.deepSeaSecondPeakThreshold == 325 )
            r.false_depth = 0.09f;
        return r;
    };
    auto s = run( d455_default(), scene );
    CHECK( s.result().rsm.removeThresh == 87 );
    CHECK( s.result().controls.deepSeaSecondPeakThreshold == 325 );
    CHECK( s.result_stats().false_depth == Approx( 0.09f ) );
}

TEST_CASE( "a close runner-up is measured again too, and the better of the two is kept", "[false-depth]" )
{
    // second peak 468 and RSM remove 87 look almost the same once; measured again, RSM remove is better
    int sp_measurements = 0, rsm_measurements = 0;
    auto scene = [&]( const depth_settings & d ) {
        stats r;
        r.good = 0.80f;
        r.false_depth = 0.10f;
        if( d.controls.deepSeaSecondPeakThreshold == 468 && d.rsm.removeThresh == 63 )
            r.false_depth = ++sp_measurements == 1 ? 0.090f : 0.096f;
        if( d.rsm.removeThresh == 87 && d.controls.deepSeaSecondPeakThreshold == 325 )
            r.false_depth = ++rsm_measurements == 1 ? 0.091f : 0.089f;
        return r;
    };
    params p = steps_only();
    p.max_rounds = 1;
    auto s = run( d455_default(), scene, p );
    CHECK( sp_measurements >= 2 );
    CHECK( rsm_measurements >= 2 );
    CHECK( s.result().rsm.removeThresh == 87 );
    CHECK( s.result().controls.deepSeaSecondPeakThreshold == 325 );
}

TEST_CASE( "a runner-up that is far behind is not measured again", "[false-depth]" )
{
    int rsm_measurements = 0;
    auto scene = [&]( const depth_settings & d ) {
        stats r;
        r.good = 0.80f;
        r.false_depth = 0.10f;
        if( d.controls.deepSeaSecondPeakThreshold == 468 && d.rsm.removeThresh == 63 )
            r.false_depth = 0.080f;
        if( d.rsm.removeThresh == 87 && d.controls.deepSeaSecondPeakThreshold == 325 && ++rsm_measurements )
            r.false_depth = 0.097f;
        return r;
    };
    params p = steps_only();
    p.max_rounds = 1;
    auto s = run( d455_default(), scene, p );
    CHECK( rsm_measurements == 1 );
    CHECK( s.result().controls.deepSeaSecondPeakThreshold == 468 );
}

// ---- which step: false depth removed per fill lost

TEST_CASE( "a step that removes less but costs far less fill is taken first", "[false-depth]" )
{
    // RSM remove removes more but costs 2% of the frame in fill; second peak removes less for nothing
    auto scene = []( const depth_settings & d ) {
        stats r;
        float const sp = float( d.controls.deepSeaSecondPeakThreshold ) - 325.f;
        float const rsm = float( d.rsm.removeThresh ) - 63.f;
        r.false_depth = 0.10f - 0.00003f * sp - 0.0004f * rsm;
        r.good = 0.80f - 0.0008f * rsm;
        return r;
    };
    params p = steps_only();
    p.max_rounds = 1;
    auto s = run( d455_default(), scene, p );
    CHECK( s.result().controls.deepSeaSecondPeakThreshold == 468 );
    CHECK( s.result().rsm.removeThresh == 63 );
}

// ---- a quarter of the way toward High Accuracy, as one more step

namespace {
// How far K1 is from the start toward High Accuracy's (155 from 60), as a share: the scene below
// stands for everything High Accuracy changes by it
float k1_share( const depth_settings & d )
{
    return ( float( d.spc.sloK1Penalty ) - 60.f ) / 95.f;
}
}  // namespace

TEST_CASE( "moves toward High Accuracy are taken while they pay within the fill budget", "[false-depth]" )
{
    // Everything High Accuracy changes together removes false depth; three quarters cost too much fill
    auto scene = []( const depth_settings & d ) {
        stats r;
        float const t = std::min( 1.f, std::max( 0.f, k1_share( d ) ) );
        r.false_depth = 0.10f - 0.04f * t;
        r.good = 0.80f - 0.06f * t * t;  // half way: 1.5% of the frame; three quarters: 3.4%
        return r;
    };
    auto s = run( d455_default(), scene, params() );
    CHECK( s.high_accuracy_share() == Approx( 0.5f ) );
    CHECK( s.result_stats().false_depth < s.baseline().false_depth );
    CHECK( s.result_stats().good >= 0.97f * 0.80f );
    CHECK( s.result().spc.sloK1Penalty >= rs2::noise_density::blend( d455_default(), -0.5f ).spc.sloK1Penalty );
}

TEST_CASE( "no move toward High Accuracy when it does not pay", "[false-depth]" )
{
    // Only second peak helps; every High Accuracy move costs fill (score thresholds, texture)
    auto scene = []( const depth_settings & d ) {
        stats r;
        r.false_depth = 0.10f - 0.0001f * ( float( d.controls.deepSeaSecondPeakThreshold ) - 325.f );
        r.good = d.controls.scoreThreshA != 1 ? 0.70f : 0.80f;
        return r;
    };
    auto s = run( d455_default(), scene, params() );
    CHECK( s.high_accuracy_share() == 0.f );
    CHECK( s.result().controls.scoreThreshA == 1 );
    CHECK( s.result().controls.deepSeaSecondPeakThreshold >= 897 );  // four steps of 143 toward 900
}

TEST_CASE( "from High Accuracy itself, no move is tried", "[false-depth]" )
{
    int measurements = 0;
    auto scene = [&]( const depth_settings & ) {
        ++measurements;
        stats r;
        r.false_depth = 0.05f;
        r.good = 0.8f;
        return r;
    };
    auto start = rs2::noise_density::high_accuracy();
    auto s = run( start, scene, params() );
    CHECK( s.high_accuracy_share() == 0.f );
    params none = steps_only();
    int const with_step = measurements;
    measurements = 0;
    run( start, scene, none );
    CHECK( with_step == measurements );
}
