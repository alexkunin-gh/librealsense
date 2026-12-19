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

// Run a search against a scene given as a function of the settings
template< class Scene >
search run( const depth_settings & start, Scene scene, params p = {} )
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

TEST_CASE( "a moved camera is detected", "[false-depth]" )
{
    window win( W, H );
    auto a = wall( 2000 ), b = wall( 2500 );
    win.add( a.data() );
    win.add( b.data() );
    CHECK( win.moved() );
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
    // K1 removes false depth for free; nothing else helps
    auto scene = []( const depth_settings & d ) {
        stats r;
        r.false_depth = 0.10f - 0.0002f * ( float( d.spc.sloK1Penalty ) - 60.f );
        r.good = 0.80f;
        return r;
    };
    auto s = run( d455_default(), scene );
    CHECK( s.result().spc.sloK1Penalty == 400 );
    CHECK( s.result().controls.deepSeaNeighborThreshold == 7 );
    CHECK( s.result().controls.deepSeaSecondPeakThreshold == 325 );
    CHECK( s.result_stats().false_depth < s.baseline().false_depth );
}

TEST_CASE( "a setting that costs more than the fill budget (3%) is not used", "[false-depth]" )
{
    // neighbor removes the most false depth but eats fill; K1 removes less, for free
    auto scene = []( const depth_settings & d ) {
        stats r;
        float const nb = float( d.controls.deepSeaNeighborThreshold ) - 7.f;
        float const k1 = float( d.spc.sloK1Penalty ) - 60.f;
        r.false_depth = 0.10f - 0.0001f * nb - 0.00005f * k1;
        r.good = 0.80f - 0.0002f * nb;
        return r;
    };
    auto s = run( d455_default(), scene );
    CHECK( s.result_stats().good >= 0.97f * 0.80f );
    CHECK( s.result().spc.sloK1Penalty == 400 );
    CHECK( s.result().controls.deepSeaNeighborThreshold < 100 );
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

TEST_CASE( "the search never loosens a setting", "[false-depth]" )
{
    auto start = d455_default();
    start.spc.sloK1Penalty = 500;               // past K1's end
    start.controls.deepSeaNeighborThreshold = 700;  // past neighbor's end
    auto scene = []( const depth_settings & d ) {
        stats r;
        r.false_depth = 0.10f - 0.0001f * float( d.controls.deepSeaSecondPeakThreshold );
        r.good = 0.8f;
        return r;
    };
    auto s = run( start, scene );
    CHECK( s.result().spc.sloK1Penalty == 500 );
    CHECK( s.result().controls.deepSeaNeighborThreshold == 700 );
    CHECK( s.result().controls.deepSeaSecondPeakThreshold > 325 );
}

TEST_CASE( "the search ends within its rounds", "[false-depth]" )
{
    int measurements = 0;
    auto scene = [&]( const depth_settings & d ) {
        ++measurements;
        stats r;  // every setting helps a little, for free
        r.false_depth = 0.5f - 0.0001f * float( d.spc.sloK1Penalty + d.controls.deepSeaNeighborThreshold
                                               + d.controls.deepSeaSecondPeakThreshold + d.rsm.removeThresh )
                      + 0.001f * float( d.controls.lrAgreeThreshold );
        r.good = 0.8f;
        return r;
    };
    params p;
    auto s = run( d455_default(), scene, p );
    CHECK( s.rounds() <= p.max_rounds );
    // the preset twice, each round a step per setting and its confirmations, then K1 alone (twice a step)
    CHECK( measurements <= 2 + p.max_rounds * 2 * int( TUNED_COUNT ) + 8 );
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

    params loose;
    loose.fill_budget = 0.05f;
    auto s = run( d455_default(), scene, loose );
    CHECK( s.result().controls.deepSeaNeighborThreshold == 7 + 148 );
    CHECK( s.result_stats().good >= 0.95f * 0.80f );
}

// ---- K1 alone, after the combined steps

TEST_CASE( "K1 alone is not tried when the search changed only K1", "[false-depth]" )
{
    auto scene = []( const depth_settings & d ) {
        stats r;
        r.false_depth = 0.10f - 0.0002f * ( float( d.spc.sloK1Penalty ) - 60.f );
        r.good = 0.80f;
        return r;
    };
    auto s = run( d455_default(), scene );
    CHECK( ! s.k1_alone_tried() );
    CHECK( s.result().spc.sloK1Penalty == 400 );
}

TEST_CASE( "K1 alone is the result when it does as well as the combined steps", "[false-depth]" )
{
    // RSM remove helps a bit more per step, so the combined steps take it with K1; but K1 alone
    // reaches the same false depth floor
    auto scene = []( const depth_settings & d ) {
        stats r;
        float const k1 = float( d.spc.sloK1Penalty ) - 60.f;   // 0..340
        float const rsm = float( d.rsm.removeThresh ) - 63.f;  // 0..97
        r.false_depth = std::max( 0.02f, 0.10f - 0.00025f * k1 - 0.001f * rsm );
        r.good = 0.80f;
        return r;
    };
    auto start = d455_default();
    auto s = run( start, scene );
    REQUIRE( s.k1_alone_tried() );
    CHECK( s.combined_result().rsm.removeThresh > 63 );
    CHECK( s.k1_alone_chosen() );
    CHECK( s.result().rsm.removeThresh == 63 );
    CHECK( s.result().controls.deepSeaNeighborThreshold == start.controls.deepSeaNeighborThreshold );
    CHECK( s.result().spc.sloK1Penalty > 60 );
    CHECK( s.result_stats().false_depth <= s.combined_stats().false_depth + params().min_gain );
}

TEST_CASE( "the combined steps stay the result when K1 alone leaves more false depth", "[false-depth]" )
{
    auto scene = []( const depth_settings & d ) {
        stats r;
        float const k1 = float( d.spc.sloK1Penalty ) - 60.f;
        float const rsm = float( d.rsm.removeThresh ) - 63.f;
        r.false_depth = 0.10f - 0.00005f * k1 - 0.0005f * rsm;  // K1 alone: at most 0.083
        r.good = 0.80f;
        return r;
    };
    auto s = run( d455_default(), scene );
    REQUIRE( s.k1_alone_tried() );
    CHECK( ! s.k1_alone_chosen() );
    CHECK( s.result().rsm.removeThresh > 63 );
    CHECK( s.k1_alone_stats().false_depth > s.result_stats().false_depth );
}

TEST_CASE( "K1 alone keeps to the fill budget", "[false-depth]" )
{
    // K1 costs fill past its second step; RSM remove is free
    auto scene = []( const depth_settings & d ) {
        stats r;
        float const k1 = float( d.spc.sloK1Penalty ) - 60.f;
        float const rsm = float( d.rsm.removeThresh ) - 63.f;
        r.false_depth = std::max( 0.02f, 0.10f - 0.00025f * k1 - 0.001f * rsm );
        r.good = k1 > 170.f ? 0.70f : 0.80f;
        return r;
    };
    auto s = run( d455_default(), scene );
    REQUIRE( s.k1_alone_tried() );
    CHECK( s.k1_alone_stats().good >= 0.97f * 0.80f );
}

// ---- noise: every kept step is measured twice

TEST_CASE( "the loaded preset is measured twice", "[false-depth]" )
{
    auto start = d455_default();
    search s( start );
    stats r;
    r.false_depth = 0.05f;
    r.good = 0.8f;
    s.measured( r );
    CHECK( ! s.done() );
    CHECK( std::memcmp( &s.next(), &start, sizeof( start ) ) == 0 );
}

TEST_CASE( "a step that only looked good once is not kept", "[false-depth]" )
{
    // K1 145's first measurement is lucky; measured again, it removes nothing
    int k1_measurements = 0;
    auto scene = [&]( const depth_settings & d ) {
        stats r;
        r.good = 0.80f;
        r.false_depth = 0.10f;
        if( d.spc.sloK1Penalty == 145 && ++k1_measurements == 1 )
            r.false_depth = 0.097f;
        return r;
    };
    auto start = d455_default();
    auto s = run( start, scene );
    CHECK( k1_measurements == 2 );
    CHECK( std::memcmp( &s.result(), &start, sizeof( start ) ) == 0 );
}

TEST_CASE( "when the best step does not hold up, the next best is tried", "[false-depth]" )
{
    // K1 145 looks best once, then much worse; RSM remove 87 is steadily good
    int k1_measurements = 0;
    auto scene = [&]( const depth_settings & d ) {
        stats r;
        r.good = 0.80f;
        r.false_depth = 0.10f;
        if( d.spc.sloK1Penalty == 145 && d.rsm.removeThresh == 63 )
            r.false_depth = ++k1_measurements == 1 ? 0.085f : 0.12f;  // together: worse than the preset
        if( d.rsm.removeThresh == 87 && d.spc.sloK1Penalty == 60 )
            r.false_depth = 0.09f;
        return r;
    };
    auto s = run( d455_default(), scene );
    CHECK( s.result().rsm.removeThresh == 87 );
    CHECK( s.result().spc.sloK1Penalty == 60 );
    CHECK( s.result_stats().false_depth == Approx( 0.09f ) );
}
