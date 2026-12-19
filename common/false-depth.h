// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#pragma once

#include "noise-density.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>

// Remove false depth, keep fill: measure the whole depth frame, then tighten a few settings of the
// loaded preset one step at a time while the good fill stays within a small budget.
//
// What is measured, over a window of frames of a still scene:
//   speck   a valid pixel in a small island of continuous depth (fewer than min_blob pixels), the
//           kind of false depth that sits off every surface
//   good    a pixel valid in most frames of the window (good_valid_ratio) and a speck in fewer
//           than half of them
//   false   a pixel that is valid at least once but is not good: specks and flicker
// Both are fractions of the frame; a hole is neither. Removing false depth never counts as losing
// fill, so the budget protects only good depth.
//
// The search starts from the loaded preset. Each round it tries one step on each setting below,
// toward its strict end, keeps the step that removes the most false depth while the good fill stays
// at least (1 - fill_budget) of the loaded preset's, and stops when the best step removes less than
// min_gain of the frame or after max_rounds. A setting the preset already has at or past its end is
// never moved: nothing is loosened.
//
// One window of frames is noisy, by a few tenths of a percent of the frame. So the loaded preset is
// measured twice, and the best step of a round is measured once more and kept only if the two
// measurements together still pass; if not, the next best step of the round is tried.
//
// When the search ends with more than K1 changed, it also tries K1 alone from the loaded preset, one
// step at a time by the same rules, the way field tuning often starts. K1 alone is the result when
// it removes as much false depth (within min_gain) as the combined steps: one setting is simpler to
// keep and to explain.
//   K1 (scanline P1)  smooths depth along scanlines (a usual first step against false depth)
//   neighbor          the check on the match costs either side of the best match
//   second peak       how far the best match must be from the next best (against shadow flicker)
//   RSM remove        how many neighbouring pixels must agree: the one spatial check
//   left-right        how far the left and right matches may disagree (5 in field-tuned presets)
namespace rs2 {
namespace false_depth {

struct params
{
    int min_blob = 20;             // a smaller island of depth is a speck
    float continuity = 0.02f;      // neighbours within this fraction of depth are one surface
    float good_valid_ratio = 0.8f; // a pixel valid in this share of the frames is steady
    float moved_ratio = 0.1f;      // this share of pixels changing depth by over 5% means motion
    float fill_budget = 0.03f;     // good fill may drop this fraction of the loaded preset's
    float min_gain = 0.002f;       // a step must remove this much false depth (fraction of frame)
    int max_rounds = 8;
    int frames = 25;               // frames measured per setting
    int settle = 3;                // frames skipped after a write
};

struct stats
{
    float good = 0.f;         // fraction of the frame
    float false_depth = 0.f;  // fraction of the frame
};

// Marks the valid pixels of one frame (0 = no depth) that sit in an island smaller than min_blob
inline void mark_specks( const uint16_t * z, int w, int h, const params & p, std::vector< uint8_t > & speck )
{
    size_t const n = size_t( w ) * h;
    speck.assign( n, 0 );
    std::vector< int > label( n, -1 );
    std::vector< int > stack, members;
    int next = 0;
    auto joined = [&]( int a, int b ) {
        int const za = z[a], zb = z[b];
        return zb != 0 && std::abs( za - zb ) <= p.continuity * float( std::max( za, zb ) );
    };
    for( int start = 0; start < int( n ); ++start )
    {
        if( z[start] == 0 || label[start] >= 0 )
            continue;
        members.clear();
        stack.assign( 1, start );
        label[start] = next;
        while( ! stack.empty() )
        {
            int const i = stack.back();
            stack.pop_back();
            members.push_back( i );
            int const x = i % w, y = i / w;
            int const nbr[4] = { x > 0 ? i - 1 : -1, x + 1 < w ? i + 1 : -1, y > 0 ? i - w : -1, y + 1 < h ? i + w : -1 };
            for( int j : nbr )
                if( j >= 0 && label[j] < 0 && joined( i, j ) )
                {
                    label[j] = next;
                    stack.push_back( j );
                }
        }
        if( int( members.size() ) < p.min_blob )
            for( int i : members )
                speck[i] = 1;
        ++next;
    }
}

// The frames measured for one setting
class window
{
public:
    window( int w, int h, params p = {} )
        : _w( w ), _h( h ), _p( p ), _valid( size_t( w ) * h, 0 ), _specks( size_t( w ) * h, 0 )
    {
    }

    void add( const uint16_t * z )
    {
        size_t const n = _valid.size();
        if( _frames == 0 )
            _first.assign( z, z + n );
        _last.assign( z, z + n );
        mark_specks( z, _w, _h, _p, _speck );
        for( size_t i = 0; i < n; ++i )
        {
            _valid[i] += z[i] != 0;
            _specks[i] += _speck[i];
        }
        ++_frames;
    }

    int frames() const { return _frames; }
    int width() const { return _w; }
    int height() const { return _h; }

    stats result() const
    {
        stats r;
        if( _frames == 0 )
            return r;
        size_t good = 0, bad = 0;
        float const steady = _p.good_valid_ratio * _frames;
        for( size_t i = 0; i < _valid.size(); ++i )
        {
            if( _valid[i] == 0 )
                continue;
            if( _valid[i] >= steady && 2 * _specks[i] < _valid[i] )
                ++good;
            else
                ++bad;
        }
        float const n = float( _valid.size() );
        r.good = good / n;
        r.false_depth = bad / n;
        return r;
    }

    // Whether the scene or camera moved between the first and the last frame
    bool moved() const
    {
        if( _frames < 2 )
            return false;
        size_t both = 0, changed = 0;
        for( size_t i = 0; i < _first.size(); ++i )
        {
            int const a = _first[i], b = _last[i];
            if( a == 0 || b == 0 )
                continue;
            ++both;
            changed += std::abs( a - b ) * 20 > std::max( a, b );  // over 5%
        }
        return both > 0 && changed > _p.moved_ratio * both;
    }

private:
    int _w, _h;
    params _p;
    int _frames = 0;
    std::vector< uint16_t > _valid, _specks;  // per pixel: frames valid, frames a speck
    std::vector< uint8_t > _speck;
    std::vector< uint16_t > _first, _last;
};


// The settings the search tightens
enum tuned : size_t
{
    TUNED_K1,
    TUNED_NEIGHBOR,
    TUNED_SECOND_PEAK,
    TUNED_RSM_REMOVE,
    TUNED_LR_AGREE,
    TUNED_COUNT
};

inline const char * tuned_name( size_t i )
{
    static const char * names[TUNED_COUNT] = { "K1", "neighbor", "second peak", "RSM remove", "left-right" };
    return i < TUNED_COUNT ? names[i] : "?";
}

// The strict end of each setting, and whether higher is stricter
inline uint32_t tuned_end( size_t i )
{
    static const uint32_t ends[TUNED_COUNT] = { 400, 600, 900, 160, 5 };
    return ends[i];
}

inline bool tuned_higher_is_stricter( size_t i )
{
    return i != TUNED_LR_AGREE;
}

inline uint32_t & tuned_value( noise_density::depth_settings & d, size_t i )
{
    switch( i )
    {
    case TUNED_K1: return d.spc.sloK1Penalty;
    case TUNED_NEIGHBOR: return d.controls.deepSeaNeighborThreshold;
    case TUNED_SECOND_PEAK: return d.controls.deepSeaSecondPeakThreshold;
    case TUNED_RSM_REMOVE: return d.rsm.removeThresh;
    default: return d.controls.lrAgreeThreshold;
    }
}

inline uint32_t tuned_value( const noise_density::depth_settings & d, size_t i )
{
    return tuned_value( const_cast< noise_density::depth_settings & >( d ), i );
}

// The search, driven from outside: write next(), measure it, pass the result to measured(), until
// done(); then write result().
class search
{
public:
    explicit search( const noise_density::depth_settings & start, params p = {} )
        : _p( p ), _start( start ), _current( start ), _next( start )
    {
        for( size_t i = 0; i < TUNED_COUNT; ++i )
        {
            int const from = int( tuned_value( start, i ) ), end = int( tuned_end( i ) );
            bool const room = tuned_higher_is_stricter( i ) ? end > from : end < from;
            // Four steps to the end; at least one register value
            _step[i] = room ? ( end - from ) / 4 : 0;
            if( room && _step[i] == 0 )
                _step[i] = end > from ? 1 : -1;
        }
    }

    bool done() const { return _phase == DONE; }
    const noise_density::depth_settings & next() const { return _phase == DONE ? _current : _next; }

    void measured( const stats & s )
    {
        switch( _phase )
        {
        case BASELINE:  // measured twice, like every step that is kept
            _first = s;
            _phase = BASELINE_AGAIN;
            ++_measurements;
            return;
        case BASELINE_AGAIN:
            _baseline = _current_stats = average( _first, s );
            start_round();
            return;
        case ROUND:
            if( _rounds == 0 && _trying == TUNED_K1 )
            {
                _first_k1 = s;  // K1 alone from the preset starts with this step
                _has_first_k1 = true;
            }
            _tried.push_back( { _trying, s } );
            try_next();
            return;
        case CONFIRM:
        {
            auto const both = average( _tried[_confirming].second, s );
            if( passes( both, _current_stats ) )
            {
                _current = stepped( _tried[_confirming].first );
                _current_stats = both;
                ++_rounds;
                start_round();
            }
            else
            {
                // The second measurement did not hold it up: try the next best of the round
                _tried.erase( _tried.begin() + _confirming );
                choose();
            }
            return;
        }
        case K1:
            if( passes( s, _k1_stats ) )
            {
                _first = s;
                _next = stepped( _k1, TUNED_K1 );
                _phase = K1_AGAIN;
                ++_measurements;
            }
            else
                k1_done();
            return;
        case K1_AGAIN:
        {
            auto const both = average( _first, s );
            if( passes( both, _k1_stats ) )
            {
                _k1 = stepped( _k1, TUNED_K1 );
                _k1_stats = both;
                next_k1();
            }
            else
                k1_done();
            return;
        }
        case DONE:
            return;
        }
    }

    // The settings the search ended with: the loaded preset if nothing helped
    const noise_density::depth_settings & result() const { return _current; }
    const stats & baseline() const { return _baseline; }
    const stats & result_stats() const { return _current_stats; }
    int rounds() const { return _rounds; }

    // K1 alone, tried when the combined steps changed more than K1: whether it was tried, whether
    // it is the result, and the combined steps it was compared with
    bool k1_alone_tried() const { return _k1_tried; }
    bool k1_alone_chosen() const { return _k1_chosen; }
    const stats & k1_alone_stats() const { return _k1_stats; }
    const noise_density::depth_settings & combined_result() const { return _combined; }
    const stats & combined_stats() const { return _combined_stats; }

    // How far through the search, for a progress line: measurements done
    int measurements() const { return _measurements; }

private:
    enum phase { BASELINE, BASELINE_AGAIN, ROUND, CONFIRM, K1, K1_AGAIN, DONE };

    static stats average( const stats & a, const stats & b )
    {
        stats r;
        r.good = 0.5f * ( a.good + b.good );
        r.false_depth = 0.5f * ( a.false_depth + b.false_depth );
        return r;
    }

    // Within the fill budget, and removing at least min_gain of the frame from `from`
    bool passes( const stats & s, const stats & from ) const
    {
        return s.good >= _baseline.good * ( 1.f - _p.fill_budget )
            && from.false_depth - s.false_depth >= _p.min_gain;
    }

    bool can_step( size_t i ) const
    {
        if( _step[i] == 0 )
            return false;
        int const v = int( tuned_value( _current, i ) ), end = int( tuned_end( i ) );
        return _step[i] > 0 ? v < end : v > end;
    }

    noise_density::depth_settings stepped( size_t i ) const { return stepped( _current, i ); }

    noise_density::depth_settings stepped( noise_density::depth_settings d, size_t i ) const
    {
        int const end = int( tuned_end( i ) );
        int v = int( tuned_value( d, i ) ) + _step[i];
        v = _step[i] > 0 ? std::min( v, end ) : std::max( v, end );
        tuned_value( d, i ) = uint32_t( v );
        return d;
    }

    void start_round()
    {
        _phase = ROUND;
        _tried.clear();
        _queue.clear();
        if( _rounds < _p.max_rounds )
            for( size_t i = 0; i < TUNED_COUNT; ++i )
                if( can_step( i ) )
                    _queue.push_back( i );
        try_next();
    }

    void try_next()
    {
        if( ! _queue.empty() )
        {
            _trying = _queue.front();
            _queue.erase( _queue.begin() );
            _next = stepped( _trying );
            ++_measurements;
            return;
        }
        choose();
    }

    // The round is over: measure the step that removed the most false depth within the budget once
    // more, and keep it if both measurements together still pass
    void choose()
    {
        int best = -1;
        float best_gain = 0.f;
        for( size_t k = 0; k < _tried.size(); ++k )
        {
            auto const & t = _tried[k];
            float const gain = _current_stats.false_depth - t.second.false_depth;
            if( passes( t.second, _current_stats ) && ( best < 0 || gain > best_gain ) )
            {
                best_gain = gain;
                best = int( k );
            }
        }
        if( best < 0 )
        {
            combined_done();
            return;
        }
        _confirming = size_t( best );
        _next = stepped( _tried[_confirming].first );
        _phase = CONFIRM;
        ++_measurements;
    }

    // The combined steps are over: try K1 alone if they changed more than K1
    void combined_done()
    {
        _combined = _current;
        _combined_stats = _current_stats;
        bool others = false;
        for( size_t i = 0; i < TUNED_COUNT; ++i )
            if( i != TUNED_K1 && tuned_value( _current, i ) != tuned_value( _start, i ) )
                others = true;
        if( ! others || _step[TUNED_K1] == 0 )
        {
            _phase = DONE;
            return;
        }
        _k1_tried = true;
        _k1 = _start;
        _k1_stats = _baseline;
        _phase = K1;
        if( _has_first_k1 )
            measured( _first_k1 );  // its first step was measured in the first round
        else
            next_k1();
    }

    void next_k1()
    {
        _phase = K1;
        if( tuned_value( _k1, TUNED_K1 ) == tuned_end( TUNED_K1 ) )
        {
            k1_done();
            return;
        }
        _next = stepped( _k1, TUNED_K1 );
        ++_measurements;
    }

    void k1_done()
    {
        _phase = DONE;
        if( tuned_value( _k1, TUNED_K1 ) != tuned_value( _start, TUNED_K1 )
            && _k1_stats.false_depth <= _combined_stats.false_depth + _p.min_gain )
        {
            _current = _k1;
            _current_stats = _k1_stats;
            _k1_chosen = true;
        }
    }

    params _p;
    noise_density::depth_settings _start, _current, _next;
    stats _baseline, _current_stats, _first;
    phase _phase = BASELINE;
    int _rounds = 0;
    int _measurements = 1;
    std::array< int, TUNED_COUNT > _step = {};
    size_t _trying = 0, _confirming = 0;
    std::vector< size_t > _queue;
    std::vector< std::pair< size_t, stats > > _tried;
    // K1 alone
    bool _k1_tried = false, _k1_chosen = false, _has_first_k1 = false;
    noise_density::depth_settings _k1 = {}, _combined = {};
    stats _k1_stats, _combined_stats, _first_k1;
};

}  // namespace false_depth
}  // namespace rs2
