// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#pragma once

#include <librealsense2/h/rs_advanced_mode_command.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

// Depth accuracy / density, one slider over the loaded preset (the "base"), from -1.5 to +1:
//   0      the base, unchanged
//   -1     High Accuracy. Between, every depth setting is that far from the base toward High
//          Accuracy; the colour on/off checks switch only at -1. Moving left never loosens the six
//          thresholds or K1 (scanline P1): one the base already has stricter keeps its value, so
//          from Default -1 is exactly High Accuracy, and from a stricter preset it is at least as strict.
//   -1.5   stricter than High Accuracy, for false depth that High Accuracy leaves (presets tuned in
//          the field). From -1 on only three settings move on, one at a time, to strict_end():
//          left-right to -1.1 (one field-tuned preset), neighbor to -1.35 (its high-neighbor variant),
//          then K1 (scanline P1) to -1.5.
//   +1     the dense end. Only the six thresholds below move, in three stages, and the texture
//          check, which turns off in the first: up to +0.4 neighbor, RSM remove and texture count
//          (floor_6, from High Accuracy, is near +0.36); from +0.4 to +0.8 the
//          primary match checks, second peak, left-right and Robbins-Monro (floor_4 is near
//          +0.79); from +0.8 to +1 median, last, for the most depth.
//
// What the six do (Waterboatman parameter list): second peak, how far the best match must be from
// the next best; left-right, how far the left-to-right and right-to-left matches may disagree;
// Robbins-Monro increment, how fast the estimate of the median match cost moves; median, how far
// the best match must be below that median; neighbor, the check on the match costs either side of
// the best one; RSM remove, how many neighbouring pixels must agree for a pixel to stay.
namespace rs2 {
namespace noise_density {

enum knob : size_t
{
    SECOND_PEAK,     // STDepthControlGroup::deepSeaSecondPeakThreshold
    LR_AGREE,        // STDepthControlGroup::lrAgreeThreshold
    NEIGHBOR,        // STDepthControlGroup::deepSeaNeighborThreshold
    MEDIAN,          // STDepthControlGroup::deepSeaMedianThreshold
    RSM_REMOVE,      // STRsm::removeThresh
    PLUS_INCREMENT,  // STDepthControlGroup::plusIncrement (Robbins-Monro)
    KNOB_COUNT
};

using thresholds = std::array< uint32_t, KNOB_COUNT >;
using positions = std::array< float, KNOB_COUNT >;  // each in [-1, 1]

// The thresholds' end on the accuracy side: High Accuracy's values
inline const thresholds & low_noise_end()
{
    static const thresholds v = { 647, 10, 108, 796, 136, 2 };
    return v;
}

// The dense end: second peak, neighbour and median off; left-right, RSM remove and Robbins-Monro
// increment as high_accuracy_with_floor_4
inline const thresholds & dense_end()
{
    static const thresholds v = { 0, 100, 0, 0, 40, 16 };
    return v;
}

inline bool dense_is_higher( size_t i )
{
    return dense_end()[i] > low_noise_end()[i];
}

// The slider's left end: -1 is High Accuracy, -1 to -1.5 the strict stage
constexpr float strictest = -1.5f;

// Where the strict stage takes its three settings, past High Accuracy. From presets tuned in the field:
// neighbor 286 and 597, left-right 5, K1 361 and 398. Higher is stricter for neighbor and K1,
// lower for left-right.
struct strict_values
{
    uint32_t neighbor;
    uint32_t lr_agree;
    uint32_t k1_penalty;  // STSloPenaltyControl::sloK1Penalty (scanline P1)
};

inline const strict_values & strict_end()
{
    static const strict_values v = { 600, 5, 400 };
    return v;
}

inline const char * knob_name( size_t i )
{
    static const char * names[KNOB_COUNT]
        = { "second peak", "left-right", "neighbor", "median", "RSM remove", "Robbins-Monro increment" };
    return i < KNOB_COUNT ? names[i] : "?";
}

// How far a position in [from, to] is through that stretch of the slider, 0 to 1
inline float stage_fraction( float position, float from, float to )
{
    return std::min( 1.f, std::max( 0.f, ( position - from ) / ( to - from ) ) );
}

// How much room a threshold has toward the dense end, from 0 (already there) to 1 (as far as High
// Accuracy, or farther)
inline float dense_room( size_t i, uint32_t value )
{
    float const dense = static_cast< float >( dense_end()[i] );
    float const strict = static_cast< float >( low_noise_end()[i] );
    float const r = ( static_cast< float >( value ) - dense ) / ( strict - dense );
    return std::min( 1.f, std::max( 0.f, r ) );
}

// Where the dense side's stages start: neighbor and RSM remove from 0, the primary match checks
// (second peak, left-right, Robbins-Monro) from primary_from, median from median_from, to 1
struct stage_bounds
{
    float primary_from;
    float median_from;
};

// Each stage is as long as the room the loaded preset leaves it: 0.4, 0.4 and 0.2 of the slider,
// each scaled by its thresholds' average room, then together stretched to fill 0 to 1. From High
// Accuracy, where every threshold has all its room, the stages are 0.4, 0.8, 1. From D455 Default,
// which has neighbor and RSM remove nearly loose already, the first stage is short, so every
// stretch of the slider changes something.
inline stage_bounds dense_stages( const thresholds & base )
{
    float const first = 0.4f * ( dense_room( NEIGHBOR, base[NEIGHBOR] ) + dense_room( RSM_REMOVE, base[RSM_REMOVE] ) ) / 2;
    float const primary = 0.4f
                        * ( dense_room( SECOND_PEAK, base[SECOND_PEAK] ) + dense_room( LR_AGREE, base[LR_AGREE] )
                            + dense_room( PLUS_INCREMENT, base[PLUS_INCREMENT] ) )
                        / 3;
    float const median = 0.2f * dense_room( MEDIAN, base[MEDIAN] );
    float const total = first + primary + median;
    if( total < 1e-6f )
        return { 0.4f, 0.8f };  // nothing to loosen: any stages will do
    return { first / total, ( first + primary ) / total };
}

// How far through a stage from `from` to `to` a position is; an empty stage is done
inline float stage_progress( float position, float from, float to )
{
    if( to <= from )
        return position >= to ? 1.f : 0.f;
    return stage_fraction( position, from, to );
}

// How far the dense side has loosened threshold `i` at a position in [0, 1]
inline float dense_stage( size_t i, float position, stage_bounds b = { 0.4f, 0.8f } )
{
    switch( i )
    {
    case NEIGHBOR:
    case RSM_REMOVE:
        return stage_progress( position, 0.f, b.primary_from );
    case MEDIAN:
        return stage_progress( position, b.median_from, 1.f );
    default:  // second peak, left-right, Robbins-Monro increment
        return stage_progress( position, b.primary_from, b.median_from );
    }
}

inline thresholds extract( const STDepthControlGroup & controls, const STRsm & rsm )
{
    thresholds t;
    t[SECOND_PEAK] = controls.deepSeaSecondPeakThreshold;
    t[LR_AGREE] = controls.lrAgreeThreshold;
    t[NEIGHBOR] = controls.deepSeaNeighborThreshold;
    t[MEDIAN] = controls.deepSeaMedianThreshold;
    t[RSM_REMOVE] = rsm.removeThresh;
    t[PLUS_INCREMENT] = controls.plusIncrement;
    return t;
}

inline void apply( const thresholds & t, STDepthControlGroup & controls, STRsm & rsm )
{
    controls.deepSeaSecondPeakThreshold = t[SECOND_PEAK];
    controls.lrAgreeThreshold = t[LR_AGREE];
    controls.deepSeaNeighborThreshold = t[NEIGHBOR];
    controls.deepSeaMedianThreshold = t[MEDIAN];
    rsm.removeThresh = t[RSM_REMOVE];
    controls.plusIncrement = t[PLUS_INCREMENT];
}

// One threshold: from `from` toward the end the position points to. A threshold that is already
// past that end keeps its value, so a position never makes it go the other way.
inline uint32_t blend_one( size_t i, uint32_t from_value, float position )
{
    if( position == 0.f )
        return from_value;
    float const end = static_cast< float >( position > 0 ? dense_end()[i] : low_noise_end()[i] );
    float const from = static_cast< float >( from_value );
    bool const toward_dense = position > 0;
    bool const end_is_higher = end > from;
    // Moving toward density goes the way the dense end lies from the low-noise end
    if( end == from || end_is_higher != ( dense_is_higher( i ) == toward_dense ) )
        return from_value;
    float const v = from + std::fabs( position ) * ( end - from );
    return static_cast< uint32_t >( std::lround( v ) );
}

inline thresholds blend( const thresholds & base, const positions & t )
{
    thresholds out;
    for( size_t i = 0; i < KNOB_COUNT; ++i )
        out[i] = blend_one( i, base[i], t[i] );
    return out;
}

inline thresholds blend( const thresholds & base, float position )
{
    positions t;
    t.fill( position );
    return blend( base, t );
}


// Every advanced-mode group that a depth preset sets and High Accuracy changes
struct depth_settings
{
    STDepthControlGroup controls;
    STRsm rsm;
    STRauSupportVectorControl rsvc;
    STColorControl color;
    STRauColorThresholdsControl rctc;
    STSloColorThresholdsControl sctc;
    STSloPenaltyControl spc;
    STHdad hdad;
};

// The SDK's High Accuracy preset (high_accuracy() in src/ds/advanced_mode/presets.cpp)
inline const depth_settings & high_accuracy()
{
    static const depth_settings ha = [] {
        depth_settings s = {};
        s.controls.plusIncrement = 2;
        s.controls.minusDecrement = 25;
        s.controls.deepSeaMedianThreshold = 796;
        s.controls.scoreThreshA = 4;
        s.controls.scoreThreshB = 2893;
        s.controls.textureDifferenceThreshold = 1722;
        s.controls.textureCountThreshold = 0;
        s.controls.deepSeaSecondPeakThreshold = 647;
        s.controls.deepSeaNeighborThreshold = 108;
        s.controls.lrAgreeThreshold = 10;
        s.rsm.rsmBypass = 0;
        s.rsm.diffThresh = 1.65625f;
        s.rsm.sloRauDiffThresh = 0.78125f;
        s.rsm.removeThresh = 136;
        s.rsvc = { 2, 6, 12, 3, 2, 7, 3, 0 };  // W, E, WE sum, N, S, NS sum, u shrink, v shrink
        s.color = { 0, 0, 1, 0, 0 };           // SAD, RAU, SLO right, SLO left, SAD normalize
        s.rctc = { 1007, 578, 803 };           // R, G, B
        s.sctc = { 30, 15, 13 };               // R, G, B
        s.spc = { 155, 190, 160, 507, 59, 493 };  // K1, K2, K1 mod1, K2 mod1, K1 mod2, K2 mod2
        s.hdad = { 6.f, 751.f, 0 };            // census, AD, ignore SAD
        return s;
    }();
    return ha;
}

inline uint32_t lerp( uint32_t a, uint32_t b, float t )
{
    return static_cast< uint32_t >( std::lround( a + t * ( static_cast< float >( b ) - static_cast< float >( a ) ) ) );
}

// `step` is the register's resolution; 0 keeps the float as it is
inline float lerp( float a, float b, float t, float step = 0.f )
{
    float v = a + t * ( b - a );
    return step > 0 ? std::round( v / step ) * step : v;
}

// `t` of the way from `from` to `end`, only if `end` is stricter; a setting is never loosened
inline uint32_t tighten( uint32_t from, uint32_t end, float t, bool higher_is_stricter )
{
    bool const stricter = higher_is_stricter ? end > from : end < from;
    return stricter ? lerp( from, end, t ) : from;
}

// An on/off setting takes the target's value only at the end
inline uint32_t flip( uint32_t a, uint32_t b, float t )
{
    return t >= 1.f ? b : a;
}

// Every setting `t` of the way from `a` to `b`, t in [0, 1]
inline depth_settings toward( const depth_settings & a, const depth_settings & b, float t )
{
    depth_settings r = a;
    auto & c = r.controls;
    c.plusIncrement = lerp( a.controls.plusIncrement, b.controls.plusIncrement, t );
    c.minusDecrement = lerp( a.controls.minusDecrement, b.controls.minusDecrement, t );
    c.deepSeaMedianThreshold = lerp( a.controls.deepSeaMedianThreshold, b.controls.deepSeaMedianThreshold, t );
    c.scoreThreshA = lerp( a.controls.scoreThreshA, b.controls.scoreThreshA, t );
    c.scoreThreshB = lerp( a.controls.scoreThreshB, b.controls.scoreThreshB, t );
    c.textureDifferenceThreshold
        = lerp( a.controls.textureDifferenceThreshold, b.controls.textureDifferenceThreshold, t );
    c.textureCountThreshold = lerp( a.controls.textureCountThreshold, b.controls.textureCountThreshold, t );
    c.deepSeaSecondPeakThreshold
        = lerp( a.controls.deepSeaSecondPeakThreshold, b.controls.deepSeaSecondPeakThreshold, t );
    c.deepSeaNeighborThreshold = lerp( a.controls.deepSeaNeighborThreshold, b.controls.deepSeaNeighborThreshold, t );
    c.lrAgreeThreshold = lerp( a.controls.lrAgreeThreshold, b.controls.lrAgreeThreshold, t );

    r.rsm.rsmBypass = flip( a.rsm.rsmBypass, b.rsm.rsmBypass, t );
    r.rsm.diffThresh = lerp( a.rsm.diffThresh, b.rsm.diffThresh, t, 1.f / 32 );
    r.rsm.sloRauDiffThresh = lerp( a.rsm.sloRauDiffThresh, b.rsm.sloRauDiffThresh, t, 1.f / 32 );
    r.rsm.removeThresh = lerp( a.rsm.removeThresh, b.rsm.removeThresh, t );

    r.rsvc.minWest = lerp( a.rsvc.minWest, b.rsvc.minWest, t );
    r.rsvc.minEast = lerp( a.rsvc.minEast, b.rsvc.minEast, t );
    r.rsvc.minWEsum = lerp( a.rsvc.minWEsum, b.rsvc.minWEsum, t );
    r.rsvc.minNorth = lerp( a.rsvc.minNorth, b.rsvc.minNorth, t );
    r.rsvc.minSouth = lerp( a.rsvc.minSouth, b.rsvc.minSouth, t );
    r.rsvc.minNSsum = lerp( a.rsvc.minNSsum, b.rsvc.minNSsum, t );
    r.rsvc.uShrink = lerp( a.rsvc.uShrink, b.rsvc.uShrink, t );
    r.rsvc.vShrink = lerp( a.rsvc.vShrink, b.rsvc.vShrink, t );

    r.color.disableSADColor = flip( a.color.disableSADColor, b.color.disableSADColor, t );
    r.color.disableRAUColor = flip( a.color.disableRAUColor, b.color.disableRAUColor, t );
    r.color.disableSLORightColor = flip( a.color.disableSLORightColor, b.color.disableSLORightColor, t );
    r.color.disableSLOLeftColor = flip( a.color.disableSLOLeftColor, b.color.disableSLOLeftColor, t );
    r.color.disableSADNormalize = flip( a.color.disableSADNormalize, b.color.disableSADNormalize, t );

    r.rctc.rauDiffThresholdRed = lerp( a.rctc.rauDiffThresholdRed, b.rctc.rauDiffThresholdRed, t );
    r.rctc.rauDiffThresholdGreen = lerp( a.rctc.rauDiffThresholdGreen, b.rctc.rauDiffThresholdGreen, t );
    r.rctc.rauDiffThresholdBlue = lerp( a.rctc.rauDiffThresholdBlue, b.rctc.rauDiffThresholdBlue, t );

    r.sctc.diffThresholdRed = lerp( a.sctc.diffThresholdRed, b.sctc.diffThresholdRed, t );
    r.sctc.diffThresholdGreen = lerp( a.sctc.diffThresholdGreen, b.sctc.diffThresholdGreen, t );
    r.sctc.diffThresholdBlue = lerp( a.sctc.diffThresholdBlue, b.sctc.diffThresholdBlue, t );

    r.spc.sloK1Penalty = lerp( a.spc.sloK1Penalty, b.spc.sloK1Penalty, t );
    r.spc.sloK2Penalty = lerp( a.spc.sloK2Penalty, b.spc.sloK2Penalty, t );
    r.spc.sloK1PenaltyMod1 = lerp( a.spc.sloK1PenaltyMod1, b.spc.sloK1PenaltyMod1, t );
    r.spc.sloK2PenaltyMod1 = lerp( a.spc.sloK2PenaltyMod1, b.spc.sloK2PenaltyMod1, t );
    r.spc.sloK1PenaltyMod2 = lerp( a.spc.sloK1PenaltyMod2, b.spc.sloK1PenaltyMod2, t );
    r.spc.sloK2PenaltyMod2 = lerp( a.spc.sloK2PenaltyMod2, b.spc.sloK2PenaltyMod2, t );

    r.hdad.lambdaCensus = lerp( a.hdad.lambdaCensus, b.hdad.lambdaCensus, t );
    r.hdad.lambdaAD = lerp( a.hdad.lambdaAD, b.hdad.lambdaAD, t );
    r.hdad.ignoreSAD = flip( a.hdad.ignoreSAD, b.hdad.ignoreSAD, t );
    return r;
}

// After a move toward High Accuracy: a threshold or K1 that the base had stricter gets its base value back
inline void keep_stricter( depth_settings & r, const depth_settings & base )
{
    auto k = extract( r.controls, r.rsm );
    auto const b = extract( base.controls, base.rsm );
    for( size_t i = 0; i < KNOB_COUNT; ++i )
    {
        bool const higher_is_stricter = ! dense_is_higher( i );
        if( higher_is_stricter ? b[i] > k[i] : b[i] < k[i] )
            k[i] = b[i];
    }
    apply( k, r.controls, r.rsm );
    r.spc.sloK1Penalty = std::max( r.spc.sloK1Penalty, base.spc.sloK1Penalty );
}

// The settings for a slider position in [strictest, 1]
inline depth_settings blend( const depth_settings & base, float position )
{
    position = std::max( position, strictest );
    if( position < 0 )
    {
        depth_settings r = toward( base, high_accuracy(), std::min( 1.f, -position ) );
        keep_stricter( r, base );
        if( position < -1.f )
        {
            // One at a time: left-right to -1.1, neighbor to -1.35, K1 to -1.5
            float const s = -1.f - position;  // 0 to 0.5
            auto const & e = strict_end();
            auto & c = r.controls;
            c.lrAgreeThreshold = tighten( c.lrAgreeThreshold, e.lr_agree, stage_fraction( s, 0.f, 0.1f ), false );
            c.deepSeaNeighborThreshold
                = tighten( c.deepSeaNeighborThreshold, e.neighbor, stage_fraction( s, 0.1f, 0.35f ), true );
            r.spc.sloK1Penalty = tighten( r.spc.sloK1Penalty, e.k1_penalty, stage_fraction( s, 0.35f, 0.5f ), true );
        }
        return r;
    }
    depth_settings r = base;
    if( position > 0 )
    {
        auto k = extract( r.controls, r.rsm );
        auto const stages = dense_stages( k );
        for( size_t i = 0; i < KNOB_COUNT; ++i )
            k[i] = blend_one( i, k[i], dense_stage( i, position, stages ) );
        apply( k, r.controls, r.rsm );
        // The texture check (on in Edge, off in every other SDK preset) turns off with neighbor and
        // RSM remove: while it is on, loosening the match checks gives low-texture surfaces no depth
        r.controls.textureCountThreshold
            = lerp( base.controls.textureCountThreshold, 0u, stage_progress( position, 0.f, stages.primary_from ) );
    }
    return r;
}

namespace detail {
inline bool close( float a, float b )
{
    // The camera may keep a float at its own resolution (1/32 for RSM)
    return std::fabs( a - b ) <= std::max( 1.f / 32, 0.001f * std::fabs( b ) );
}
}  // namespace detail

// Whether the camera still has what we wrote (integers exactly, floats to the register's resolution)
inline bool same( const depth_settings & a, const depth_settings & b )
{
    auto bytes = []( const void * p, const void * q, size_t n ) { return std::equal( (const char *)p, (const char *)p + n, (const char *)q ); };
    return bytes( &a.controls, &b.controls, sizeof( a.controls ) )
        && a.rsm.rsmBypass == b.rsm.rsmBypass && a.rsm.removeThresh == b.rsm.removeThresh
        && detail::close( a.rsm.diffThresh, b.rsm.diffThresh )
        && detail::close( a.rsm.sloRauDiffThresh, b.rsm.sloRauDiffThresh )
        && bytes( &a.rsvc, &b.rsvc, sizeof( a.rsvc ) ) && bytes( &a.color, &b.color, sizeof( a.color ) )
        && bytes( &a.rctc, &b.rctc, sizeof( a.rctc ) ) && bytes( &a.sctc, &b.sctc, sizeof( a.sctc ) )
        && bytes( &a.spc, &b.spc, sizeof( a.spc ) ) && a.hdad.ignoreSAD == b.hdad.ignoreSAD
        && detail::close( a.hdad.lambdaCensus, b.hdad.lambdaCensus )
        && detail::close( a.hdad.lambdaAD, b.hdad.lambdaAD );
}

// The slider's position and the settings it applies to. Every move is applied to the base, never
// on top of the previous write.
class slider
{
public:
    // `camera` is what the camera has now. If that is not what we last wrote (a preset or JSON was
    // loaded, or a setting was edited), it becomes the base. Returns the settings to write: the
    // position's, or with `show_base` what A shows: the base, or what compare_with() gave (an A/B
    // comparison; the position is kept).
    depth_settings move( const depth_settings & camera, float position, bool show_base = false )
    {
        if( ! _has_base || ! same( camera, _last_written ) )
        {
            // A first move after reset() keeps the comparison; an outside change ends it
            if( _has_base )
                _has_compare = false;
            _base = camera;
            _has_base = true;
        }
        _position = position;
        _last_written = show_base ? ( _has_compare ? _compare : _base ) : blend( _base, _position );
        return _last_written;
    }

    // After Remove false depth: A shows the settings from before it, while the slider moves from its
    // result. Call after reset(); the next reset() or an outside change ends it.
    void compare_with( const depth_settings & before )
    {
        _compare = before;
        _has_compare = true;
    }

    // A preset or JSON was loaded
    void reset()
    {
        _has_base = false;
        _has_compare = false;
        _position = 0.f;
    }

    float position() const { return _position; }

private:
    bool _has_base = false;
    float _position = 0.f;
    depth_settings _base = {};
    depth_settings _last_written = {};
    bool _has_compare = false;
    depth_settings _compare = {};
};

}  // namespace noise_density
}  // namespace rs2
