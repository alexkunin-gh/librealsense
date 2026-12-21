// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

//#cmake:dependencies realsense2

#include <unit-tests/catch.h>

#include <common/noise-density.h>

#include <cstdlib>
#include <cstring>

using namespace rs2::noise_density;

namespace {

// The D455 Default preset (default_450_mid_low_res in src/ds/advanced_mode/presets.cpp)
depth_settings d455_default()
{
    depth_settings s = {};
    s.controls.plusIncrement = 10;
    s.controls.minusDecrement = 10;
    s.controls.deepSeaMedianThreshold = 500;
    s.controls.scoreThreshA = 1;
    s.controls.scoreThreshB = 2047;
    s.controls.textureDifferenceThreshold = 0;
    s.controls.textureCountThreshold = 0;
    s.controls.deepSeaSecondPeakThreshold = 325;
    s.controls.deepSeaNeighborThreshold = 7;
    s.controls.lrAgreeThreshold = 24;
    s.rsm.rsmBypass = 0;
    s.rsm.diffThresh = 4.f;
    s.rsm.sloRauDiffThresh = 1.f;
    s.rsm.removeThresh = 63;
    s.rsvc = { 1, 1, 3, 1, 1, 3, 3, 1 };
    s.color = { 0, 0, 0, 0, 0 };
    s.rctc = { 51, 51, 51 };
    s.sctc = { 72, 72, 72 };
    s.spc = { 60, 342, 105, 190, 70, 130 };
    s.hdad = { 26.f, 800.f, 0 };
    return s;
}

thresholds knobs( const depth_settings & s )
{
    return extract( s.controls, s.rsm );
}

bool identical( const depth_settings & a, const depth_settings & b )
{
    return std::memcmp( &a, &b, sizeof( a ) ) == 0;
}

}  // namespace


// ---- the six thresholds on their own

TEST_CASE( "zero gives the base thresholds", "[noise-density]" )
{
    auto base = knobs( d455_default() );
    CHECK( blend( base, 0.f ) == base );
}

TEST_CASE( "+1 takes the thresholds to the dense end", "[noise-density]" )
{
    auto out = blend( knobs( d455_default() ), 1.f );
    CHECK( out[SECOND_PEAK] == 0 );
    CHECK( out[LR_AGREE] == 100 );
    CHECK( out[NEIGHBOR] == 0 );
    CHECK( out[MEDIAN] == 0 );
    CHECK( out[RSM_REMOVE] == 40 );
    CHECK( out[PLUS_INCREMENT] == 16 );
}

TEST_CASE( "halfway rounds to the nearest register value", "[noise-density]" )
{
    auto out = blend( knobs( d455_default() ), 0.5f );
    CHECK( out[SECOND_PEAK] == 163 );  // 325 / 2 = 162.5
    CHECK( out[LR_AGREE] == 62 );      // 24 + 76 / 2
}

TEST_CASE( "a threshold already past an end is never moved backwards", "[noise-density]" )
{
    auto base = knobs( d455_default() );
    base[SECOND_PEAK] = 900;  // stricter than 647
    base[LR_AGREE] = 200;     // looser than 100

    CHECK( blend( base, -1.f )[SECOND_PEAK] == 900 );
    CHECK( blend( base, -0.3f )[SECOND_PEAK] == 900 );
    CHECK( blend( base, 1.f )[LR_AGREE] == 200 );
    CHECK( blend( base, 0.3f )[LR_AGREE] == 200 );
}

TEST_CASE( "a position for one threshold moves only that threshold", "[noise-density]" )
{
    auto base = knobs( d455_default() );
    positions t = {};
    t[MEDIAN] = 1.f;
    auto out = blend( base, t );
    CHECK( out[MEDIAN] == 0 );
    for( size_t i = 0; i < KNOB_COUNT; ++i )
        if( i != MEDIAN )
            CHECK( out[i] == base[i] );
}


// ---- the slider over all the depth settings

TEST_CASE( "0 leaves the base exactly as it is", "[noise-density]" )
{
    CHECK( identical( blend( d455_default(), 0.f ), d455_default() ) );
}

TEST_CASE( "-1 from D455 Default is exactly High Accuracy", "[noise-density]" )
{
    CHECK( identical( blend( d455_default(), -1.f ), high_accuracy() ) );
}

TEST_CASE( "halfway to High Accuracy moves every setting halfway", "[noise-density]" )
{
    auto r = blend( d455_default(), -0.5f );
    CHECK( r.controls.textureDifferenceThreshold == 861 );  // 0 -> 1722
    CHECK( r.controls.scoreThreshB == 2470 );               // 2047 -> 2893
    CHECK( r.rsvc.minWEsum == 8 );                          // 3 -> 12, 7.5 rounds up
    CHECK( r.spc.sloK2PenaltyMod1 == 349 );                 // 190 -> 507, 348.5 rounds up
    CHECK( r.hdad.lambdaCensus == 16.f );                   // 26 -> 6
    CHECK( r.rsm.diffThresh == 2.84375f );                  // 4 -> 1.65625 = 2.828125, at 1/32 steps
    // the on/off colour check waits for -1
    CHECK( r.color.disableSLORightColor == 0 );
    CHECK( blend( d455_default(), -0.99f ).color.disableSLORightColor == 0 );
}

// ---- the strict stage, past High Accuracy (-1 to -1.5)

namespace {

// High Accuracy with the strict stage's two settings at `neighbor` and `lr`
depth_settings high_accuracy_with( uint32_t neighbor, uint32_t lr )
{
    depth_settings s = high_accuracy();
    s.controls.deepSeaNeighborThreshold = neighbor;
    s.controls.lrAgreeThreshold = lr;
    return s;
}

}  // namespace

TEST_CASE( "-1.5 from D455 Default is High Accuracy with the strict end", "[noise-density]" )
{
    CHECK( identical( blend( d455_default(), -1.5f ), high_accuracy_with( 600, 5 ) ) );
}

TEST_CASE( "the strict stage tightens left-right, then neighbor", "[noise-density]" )
{
    // -1 to -1.1: left-right 10 -> 5
    CHECK( identical( blend( d455_default(), -1.04f ), high_accuracy_with( 108, 8 ) ) );
    CHECK( identical( blend( d455_default(), -1.1f ), high_accuracy_with( 108, 5 ) ) );
    // -1.1 to -1.5: neighbor 108 -> 600
    CHECK( identical( blend( d455_default(), -1.3f ), high_accuracy_with( 354, 5 ) ) );  // 108 + 0.5 * 492
}

TEST_CASE( "the strict stage leaves K1 at High Accuracy's", "[noise-density]" )
{
    // K1 is a cost penalty, not a filter: past High Accuracy it would smooth the depth that is kept
    for( float p : { -1.f, -1.1f, -1.3f, -1.5f } )
        CHECK( blend( d455_default(), p ).spc.sloK1Penalty == high_accuracy().spc.sloK1Penalty );
}

TEST_CASE( "the strict stage reaches the field-tuned presets", "[noise-density]" )
{
    // A field-tuned preset: High Accuracy with left-right 5
    CHECK( knobs( blend( d455_default(), -1.1f ) ) == knobs( high_accuracy_with( 108, 5 ) ) );
    // Its high-neighbor variant: neighbor 597 too, within a step of the slider (about 12)
    auto r = blend( d455_default(), -1.498f );
    CHECK( r.controls.lrAgreeThreshold == 5 );
    CHECK( std::abs( int( r.controls.deepSeaNeighborThreshold ) - 597 ) <= 2 );
    CHECK( r.spc.sloK1Penalty == 155 );
}

TEST_CASE( "a position past -1.5 stays at -1.5", "[noise-density]" )
{
    CHECK( identical( blend( d455_default(), -2.f ), blend( d455_default(), -1.5f ) ) );
}

TEST_CASE( "moving left never loosens a stricter preset", "[noise-density]" )
{
    // A field-tuned base, stricter than High Accuracy in four thresholds and K1
    auto base = d455_default();
    base.controls.deepSeaNeighborThreshold = 597;
    base.controls.lrAgreeThreshold = 5;
    base.controls.deepSeaSecondPeakThreshold = 800;
    base.controls.plusIncrement = 1;
    base.spc.sloK1Penalty = 361;

    for( float p : { -0.5f, -1.f } )
    {
        auto r = blend( base, p );
        CHECK( r.controls.deepSeaNeighborThreshold == 597 );
        CHECK( r.controls.lrAgreeThreshold == 5 );
        CHECK( r.controls.deepSeaSecondPeakThreshold == 800 );
        CHECK( r.controls.plusIncrement == 1 );
        CHECK( r.spc.sloK1Penalty == 361 );
    }
    // The looser settings still reach High Accuracy at -1
    CHECK( blend( base, -1.f ).controls.deepSeaMedianThreshold == 796 );
    CHECK( blend( base, -1.f ).controls.scoreThreshB == 2893 );

    // The strict stage starts from there: neighbor 597 -> 600, left-right already 5, K1 kept
    auto s = blend( base, -1.5f );
    CHECK( s.controls.deepSeaNeighborThreshold == 600 );
    CHECK( s.controls.lrAgreeThreshold == 5 );
    CHECK( s.spc.sloK1Penalty == 361 );
    CHECK( s.controls.deepSeaSecondPeakThreshold == 800 );
}

TEST_CASE( "the strict stage never loosens a setting beyond its end", "[noise-density]" )
{
    auto base = d455_default();
    base.controls.deepSeaNeighborThreshold = 900;
    base.spc.sloK1Penalty = 500;
    auto r = blend( base, -1.5f );
    CHECK( r.controls.deepSeaNeighborThreshold == 900 );
    CHECK( r.spc.sloK1Penalty == 500 );
}

TEST_CASE( "+1 moves only the six thresholds", "[noise-density]" )
{
    auto base = d455_default();
    auto r = blend( base, 1.f );
    CHECK( knobs( r ) == blend( knobs( base ), 1.f ) );
    CHECK( r.controls.textureDifferenceThreshold == base.controls.textureDifferenceThreshold );
    CHECK( r.controls.scoreThreshB == base.controls.scoreThreshB );
    CHECK( r.rsm.diffThresh == base.rsm.diffThresh );
    CHECK( std::memcmp( &r.spc, &base.spc, sizeof( r.spc ) ) == 0 );
    CHECK( r.hdad.lambdaAD == base.hdad.lambdaAD );
}

// The SDK's Edge preset: D455 Default with the texture check on and RSM bypassed
depth_settings edge()
{
    auto s = d455_default();
    s.controls.textureCountThreshold = 24;
    s.controls.textureDifferenceThreshold = 126;
    s.rsm.rsmBypass = 1;
    return s;
}

TEST_CASE( "the texture check turns off in the first dense stage", "[noise-density]" )
{
    auto const base = edge();
    auto const b = dense_stages( knobs( base ) );
    CHECK( blend( base, b.primary_from / 2 ).controls.textureCountThreshold == 12 );  // 24 -> 0, halfway
    CHECK( blend( base, b.primary_from ).controls.textureCountThreshold == 0 );
    CHECK( blend( base, 1.f ).controls.textureCountThreshold == 0 );
    // Only the count: with it at 0 the difference threshold does nothing
    CHECK( blend( base, 1.f ).controls.textureDifferenceThreshold == 126 );
    // Not on the left side's account: 0 leaves it
    CHECK( blend( base, 0.f ).controls.textureCountThreshold == 24 );
}

TEST_CASE( "a preset with the texture check off is not changed by it", "[noise-density]" )
{
    for( int step = 0; step <= 100; step += 5 )
        CHECK( blend( d455_default(), step / 100.f ).controls.textureCountThreshold == 0 );
}

TEST_CASE( "every threshold moves one way as the slider moves", "[noise-density]" )
{
    auto prev = knobs( blend( d455_default(), -1.f ) );
    for( int step = -99; step <= 100; ++step )
    {
        auto cur = knobs( blend( d455_default(), step / 100.f ) );
        for( size_t i = 0; i < KNOB_COUNT; ++i )
        {
            INFO( "knob " << knob_name( i ) << " at " << step );
            if( dense_is_higher( i ) )
                CHECK( cur[i] >= prev[i] );
            else
                CHECK( cur[i] <= prev[i] );
        }
        prev = cur;
    }
}


// ---- the dense side is staged, each stage as long as the room the loaded preset leaves it

TEST_CASE( "from High Accuracy the stages are 0 to +0.4, +0.4 to +0.8, +0.8 to +1", "[noise-density]" )
{
    auto const b = dense_stages( knobs( high_accuracy() ) );
    CHECK( b.primary_from == Approx( 0.4f ) );
    CHECK( b.median_from == Approx( 0.8f ) );
}

TEST_CASE( "from High Accuracy up to +0.4 loosens only neighbor and RSM remove", "[noise-density]" )
{
    auto r = blend( high_accuracy(), 0.2f );
    CHECK( r.controls.deepSeaNeighborThreshold == 54 );  // 108 -> 0
    CHECK( r.rsm.removeThresh == 88 );                   // 136 -> 40
    CHECK( r.controls.deepSeaSecondPeakThreshold == 647 );
    CHECK( r.controls.lrAgreeThreshold == 10 );
    CHECK( r.controls.plusIncrement == 2 );
    CHECK( r.controls.deepSeaMedianThreshold == 796 );
}

TEST_CASE( "a stage the loaded preset has little room for is short", "[noise-density]" )
{
    // D455 Default: neighbor 7 and RSM remove 63 are nearly at their dense end (0, 40), so their
    // stage is short; second peak, left-right, Robbins-Monro and median get the rest
    auto const b = dense_stages( knobs( d455_default() ) );
    CHECK( b.primary_from == Approx( 0.1439f ).epsilon( 0.01 ) );
    CHECK( b.median_from == Approx( 0.7032f ).epsilon( 0.01 ) );
}

TEST_CASE( "from D455 Default each stretch of the slider changes something", "[noise-density]" )
{
    auto const base = d455_default();
    auto const b = dense_stages( knobs( base ) );

    auto r = blend( base, b.primary_from / 2 );
    CHECK( r.controls.deepSeaNeighborThreshold == 4 );  // 7 -> 0, halfway
    CHECK( r.rsm.removeThresh == 52 );                  // 63 -> 40, halfway
    CHECK( r.controls.deepSeaSecondPeakThreshold == 325 );

    r = blend( base, ( b.primary_from + b.median_from ) / 2 );
    CHECK( r.controls.deepSeaNeighborThreshold == 0 );
    CHECK( r.rsm.removeThresh == 40 );
    CHECK( std::abs( int( r.controls.deepSeaSecondPeakThreshold ) - 162 ) <= 1 );  // 325 -> 0, halfway
    CHECK( std::abs( int( r.controls.lrAgreeThreshold ) - 62 ) <= 1 );             // 24 -> 100, halfway
    CHECK( r.controls.plusIncrement == 13 );                                       // 10 -> 16, halfway
    CHECK( r.controls.deepSeaMedianThreshold == 500 );

    // At +0.5, where the old fixed stages had barely started the primary checks
    r = blend( base, 0.5f );
    CHECK( r.controls.deepSeaSecondPeakThreshold < 150 );
    CHECK( r.controls.lrAgreeThreshold > 65 );
}

TEST_CASE( "median loosens last", "[noise-density]" )
{
    auto const base = d455_default();
    auto const b = dense_stages( knobs( base ) );
    auto r = blend( base, b.median_from );
    CHECK( r.controls.deepSeaSecondPeakThreshold == 0 );
    CHECK( r.controls.lrAgreeThreshold == 100 );
    CHECK( r.controls.deepSeaMedianThreshold == 500 );
    CHECK( std::abs( int( blend( base, ( b.median_from + 1.f ) / 2 ).controls.deepSeaMedianThreshold ) - 250 ) <= 1 );
    CHECK( blend( base, 1.f ).controls.deepSeaMedianThreshold == 0 );
}

TEST_CASE( "a stage with no room is skipped", "[noise-density]" )
{
    auto t = knobs( high_accuracy() );
    t[NEIGHBOR] = 0;
    t[RSM_REMOVE] = 40;
    auto const b = dense_stages( t );
    CHECK( b.primary_from == 0.f );
    CHECK( b.median_from == Approx( 0.8f / 1.2f * 1.f ).epsilon( 0.001 ) );  // 0.4 : 0.2 of what is left
}

TEST_CASE( "a preset already at the dense end keeps the fixed stages", "[noise-density]" )
{
    auto const b = dense_stages( dense_end() );
    CHECK( b.primary_from == Approx( 0.4f ) );
    CHECK( b.median_from == Approx( 0.8f ) );
}

TEST_CASE( "from High Accuracy the slider reaches the floor presets", "[noise-density]" )
{
    // floor_6: 626, 10, 10, 492, 54, 2
    thresholds const near_floor_6 = { 647, 10, 11, 796, 50, 2 };
    CHECK( knobs( blend( high_accuracy(), 0.36f ) ) == near_floor_6 );
    // floor_4 (high_accuracy_with_floor_4): 20, 100, 30, 796, 40, 16
    thresholds const near_floor_4 = { 16, 98, 0, 796, 40, 16 };
    CHECK( knobs( blend( high_accuracy(), 0.79f ) ) == near_floor_4 );
}


// ---- the slider's memory

TEST_CASE( "the slider starts from the camera's settings and keeps that base", "[noise-density]" )
{
    auto const camera = d455_default();
    slider s;

    auto written = s.move( camera, -0.5f );
    CHECK( identical( written, blend( camera, -0.5f ) ) );

    // Moving again starts from the same base, not from the last write
    written = s.move( written, 0.25f );
    CHECK( identical( written, blend( camera, 0.25f ) ) );
    CHECK( s.position() == 0.25f );

    // Back at 0 restores the camera's settings
    CHECK( identical( s.move( written, 0.f ), camera ) );
}

TEST_CASE( "a float the camera keeps at its own resolution is not an outside change", "[noise-density]" )
{
    auto const camera = d455_default();
    slider s;
    auto written = s.move( camera, -0.3f );
    auto read_back = written;
    read_back.hdad.lambdaAD += 0.01f;
    // Still the same base: going back to 0 gives the original settings
    CHECK( identical( s.move( read_back, 0.f ), camera ) );
}

TEST_CASE( "settings changed outside the slider become the new base", "[noise-density]" )
{
    auto const camera = d455_default();
    slider s;
    auto written = s.move( camera, 0.5f );

    auto edited = written;
    edited.spc.sloK1Penalty = 333;
    CHECK( identical( s.move( edited, 0.f ), edited ) );
}

TEST_CASE( "reset puts the slider at 0 and takes a new base on the next move", "[noise-density]" )
{
    auto const camera = d455_default();
    slider s;
    auto written = s.move( camera, 0.5f );
    s.reset();
    CHECK( s.position() == 0.f );
    // A preset load that happens to leave our last write in place still becomes the base
    CHECK( identical( s.move( written, 0.f ), written ) );
}

TEST_CASE( "showing the base writes the base and keeps the position", "[noise-density]" )
{
    auto const camera = d455_default();
    slider s;
    auto const b = s.move( camera, -1.25f );  // the slider's position
    auto const a = s.move( b, -1.25f, true );  // A: the loaded preset
    CHECK( identical( a, camera ) );
    CHECK( s.position() == -1.25f );
    // Back to B: the camera now has the base, which we wrote, so the base is kept
    CHECK( identical( s.move( a, -1.25f ), b ) );
}

TEST_CASE( "an outside change while showing the base becomes the new base", "[noise-density]" )
{
    slider s;
    auto const a = s.move( d455_default(), -1.f, true );
    auto edited = a;
    edited.controls.deepSeaMedianThreshold = 123;
    CHECK( identical( s.move( edited, 0.f, true ), edited ) );
    CHECK( identical( s.move( edited, 0.f ), edited ) );
}

TEST_CASE( "after Remove false depth, A shows the preset from before it", "[noise-density]" )
{
    auto const before = d455_default();
    auto after = before;  // what Remove false depth wrote
    after.spc.sloK1Penalty = 145;
    slider s;
    s.reset();
    s.compare_with( before );

    // B is the result, A the preset from before; flipping keeps both
    CHECK( identical( s.move( after, 0.f ), after ) );
    auto const a = s.move( after, 0.f, true );
    CHECK( identical( a, before ) );
    CHECK( identical( s.move( a, 0.f ), after ) );

    // The slider still moves from the result, and A is still the preset from before
    auto const b = s.move( after, -0.5f );
    CHECK( identical( b, blend( after, -0.5f ) ) );
    CHECK( identical( s.move( b, -0.5f, true ), before ) );
}

TEST_CASE( "a preset or JSON ends the comparison with the preset from before", "[noise-density]" )
{
    auto const before = d455_default();
    auto after = before;
    after.spc.sloK1Penalty = 145;
    slider s;
    s.reset();
    s.compare_with( before );
    s.move( after, 0.f );

    s.reset();
    CHECK( identical( s.move( after, 0.f, true ), after ) );
}

TEST_CASE( "an outside change while showing the preset from before becomes the new base", "[noise-density]" )
{
    auto const before = d455_default();
    auto after = before;
    after.spc.sloK1Penalty = 145;
    slider s;
    s.reset();
    s.compare_with( before );
    auto const a = s.move( after, 0.f, true );
    auto edited = a;
    edited.controls.deepSeaMedianThreshold = 123;
    // The comparison is over: A is the edited settings, B too at 0
    CHECK( identical( s.move( edited, 0.f, true ), edited ) );
    CHECK( identical( s.move( edited, 0.f ), edited ) );
}
