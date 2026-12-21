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

// Remove false depth, keep fill: measure the whole depth frame (or a region of it, such as the Depth
// Quality Tool's ROI), then tighten a few settings of the loaded preset one step at a time while the
// good fill stays within a small budget.
//
// What is measured, over a window of frames of a still scene:
//   speck   a valid pixel in a small island of continuous depth (fewer than min_blob pixels), the
//           kind of false depth that sits off every surface
//   good    a pixel valid in most frames of the window (good_valid_ratio) and a speck in none of
//           them: one frame cut off from its surface is enough to make it false
//   false   a pixel that is valid at least once but is not good: specks and flicker
// Both are fractions of the frame; a hole is neither. Removing false depth never counts as losing
// fill, so the budget protects only good depth.
//
// The search starts from the loaded preset. Each round it tries one step on each setting below,
// toward its strict end, and one more step that moves every setting of the loaded preset a quarter
// further toward High Accuracy (the slider's blend: about 40 settings, those below included). A step
// passes when it removes at least min_gain of the frame and the good fill stays at least
// (1 - fill_budget) of the loaded preset's. Of the steps that pass, the round keeps the one that
// removes the most false depth per good fill lost, so the budget goes to the cheapest steps first.
// The search stops when no step passes or after max_rounds. A setting the preset already has at or
// past its end is never moved: nothing is loosened.
//
// One window of frames is noisy, by about a tenth of a percent of the frame, and more frames do not
// make it steadier. So the loaded preset is measured twice, and the best step of a round is measured
// once more and kept only if the two measurements together still pass; if not, the next best step of
// the round is tried. A runner-up worth nearly as much is measured again too, and the better of the
// two averages wins.
//
//   neighbor          the check on the match costs either side of the best match
//   second peak       how far the best match must be from the next best (against shadow flicker)
//   RSM remove        how many neighbouring pixels must agree: the one spatial check
//   left-right        how far the left and right matches may disagree (5 in field-tuned presets)
//   median            how far the best match must be below the median cost (against flicker on
//                     low-texture surfaces); up to High Accuracy's 796
//
// All of these are filters: they only drop pixels, never change the depth of one that is kept, so
// the measurement (steady depth against flicker) judges them fairly. K1 (scanline P1) is not tried
// on its own: it is a cost penalty that smooths the depth that is kept, which a steadiness measure
// cannot see; only the step toward High Accuracy moves it, and only as far as High Accuracy's.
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
    float fill_floor = 0.002f;     // a step losing less good fill than this counts as losing this much
    float close_ratio = 0.7f;      // a runner-up worth this share of the best step is measured again too
    float high_accuracy_step = 0.25f;  // each round may also move this much further toward High Accuracy
    int frames = 15;               // frames measured per setting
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

// The part of the frame to measure, in depth pixels, max exclusive (as the Depth Quality Tool's
// ROI). Empty: the whole frame.
struct region
{
    int min_x = 0, min_y = 0, max_x = 0, max_y = 0;
    bool empty() const { return max_x <= min_x || max_y <= min_y; }
};

// The frames measured for one setting. Specks are found on the whole frame, so an island cut by the
// region's edge is judged by its full size; only the pixels inside the region are counted.
class window
{
public:
    window( int w, int h, params p = {}, region r = {} )
        : _w( w ), _h( h ), _p( p ), _valid( size_t( w ) * h, 0 ), _specks( size_t( w ) * h, 0 )
        , _sum_early( size_t( w ) * h, 0 ), _sum_late( size_t( w ) * h, 0 ), _n_early( size_t( w ) * h, 0 )
        , _n_late( size_t( w ) * h, 0 )
    {
        if( r.empty() )
            r = { 0, 0, w, h };
        _r.min_x = std::max( 0, r.min_x );
        _r.min_y = std::max( 0, r.min_y );
        _r.max_x = std::min( w, r.max_x );
        _r.max_y = std::min( h, r.max_y );
        if( _r.empty() )
            _r = { 0, 0, w, h };
    }

    void add( const uint16_t * z )
    {
        size_t const n = _valid.size();
        mark_specks( z, _w, _h, _p, _speck );
        // The first half of the frames against the rest, for motion
        bool const early = _frames < half();
        auto & sum = early ? _sum_early : _sum_late;
        auto & cnt = early ? _n_early : _n_late;
        ( early ? _frames_early : _frames_late ) += 1;
        for( size_t i = 0; i < n; ++i )
        {
            _valid[i] += z[i] != 0;
            _specks[i] += _speck[i];
            if( z[i] )
            {
                sum[i] += z[i];
                ++cnt[i];
            }
        }
        ++_frames;
    }

    int frames() const { return _frames; }
    int width() const { return _w; }
    int height() const { return _h; }
    const region & measured_region() const { return _r; }

    // Fractions of the region
    stats result() const
    {
        stats r;
        if( _frames == 0 )
            return r;
        size_t good = 0, bad = 0;
        float const steady = _p.good_valid_ratio * _frames;
        for( int y = _r.min_y; y < _r.max_y; ++y )
            for( int x = _r.min_x; x < _r.max_x; ++x )
            {
                size_t const i = size_t( y ) * _w + x;
                if( _valid[i] == 0 )
                    continue;
                if( _valid[i] >= steady && _specks[i] == 0 )
                    ++good;
                else
                    ++bad;
            }
        float const n = float( _r.max_x - _r.min_x ) * float( _r.max_y - _r.min_y );
        r.good = good / n;
        r.false_depth = bad / n;
        return r;
    }

    // The share of the region's steady pixels whose average depth over the first half of the frames
    // and over the rest differ by over 5%. Averages, not two single frames: at a few metres the
    // depth of a still scene swings by 5% from frame to frame. Steady: depth in at least half the
    // frames of each half, so flicker (false depth) does not count.
    float motion_share() const
    {
        if( _frames_early == 0 || _frames_late == 0 )
            return 0.f;
        size_t both = 0, changed = 0;
        for( int y = _r.min_y; y < _r.max_y; ++y )
            for( int x = _r.min_x; x < _r.max_x; ++x )
            {
                size_t const i = size_t( y ) * _w + x;
                if( _n_early[i] * 2 < _frames_early || _n_late[i] * 2 < _frames_late )
                    continue;
                double const a = double( _sum_early[i] ) / _n_early[i], b = double( _sum_late[i] ) / _n_late[i];
                ++both;
                changed += std::abs( a - b ) * 20 > std::max( a, b );  // over 5%
            }
        return both ? float( changed ) / both : 0.f;
    }

    // Whether the scene or camera moved inside the region during the frames
    bool moved() const { return motion_share() > _p.moved_ratio; }

private:
    int half() const { return std::max( 1, _p.frames / 2 ); }

    int _w, _h;
    params _p;
    region _r;
    int _frames = 0;
    std::vector< uint16_t > _valid, _specks;  // per pixel: frames valid, frames a speck
    std::vector< uint8_t > _speck;
    // Per pixel, for motion: the depth summed over the first half of the frames and over the rest,
    // and in how many frames it had depth
    std::vector< uint32_t > _sum_early, _sum_late;
    std::vector< uint16_t > _n_early, _n_late;
    int _frames_early = 0, _frames_late = 0;
};


// The settings the search tightens
enum tuned : size_t
{
    TUNED_NEIGHBOR,
    TUNED_SECOND_PEAK,
    TUNED_RSM_REMOVE,
    TUNED_LR_AGREE,
    TUNED_MEDIAN,
    TUNED_COUNT
};

inline const char * tuned_name( size_t i )
{
    static const char * names[TUNED_COUNT] = { "neighbor", "second peak", "RSM remove", "left-right", "median" };
    return i < TUNED_COUNT ? names[i] : "?";
}

// The strict end of each setting, and whether higher is stricter
inline uint32_t tuned_end( size_t i )
{
    static const uint32_t ends[TUNED_COUNT] = { 600, 900, 160, 5, 796 };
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
    case TUNED_NEIGHBOR: return d.controls.deepSeaNeighborThreshold;
    case TUNED_SECOND_PEAK: return d.controls.deepSeaSecondPeakThreshold;
    case TUNED_RSM_REMOVE: return d.rsm.removeThresh;
    case TUNED_MEDIAN: return d.controls.deepSeaMedianThreshold;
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
            _trying.first = _trying.s = s;
            _tried.push_back( _trying );
            try_next();
            return;
        case CONFIRM:
        {
            auto & c = _tried[_confirm.front()];
            c.s = average( c.first, s );
            c.confirmed = true;
            _confirm.erase( _confirm.begin() );
            if( ! _confirm.empty() )
            {
                _next = _tried[_confirm.front()].settings;
                ++_measurements;
                return;
            }
            // A step the second measurement does not hold up is out of the round
            _tried.erase( std::remove_if( _tried.begin(), _tried.end(),
                                          [this]( const candidate & t )
                                          { return t.confirmed && ! passes( t.s, _current_stats ); } ),
                          _tried.end() );
            choose();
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

    // How far the result moved every setting of the loaded preset toward High Accuracy (0 to 1),
    // before the single settings' own steps
    float high_accuracy_share() const { return _share; }

    // How far through the search, for a progress line: measurements done
    int measurements() const { return _measurements; }

private:
    enum phase { BASELINE, BASELINE_AGAIN, ROUND, CONFIRM, DONE };

    // One step tried in a round: a setting (tuned), or every setting further toward High Accuracy
    // (tuned < 0, to `share` of the way)
    struct candidate
    {
        noise_density::depth_settings settings;
        int tuned = -1;
        float share = 0.f;
        stats first, s;  // its first measurement; s is the average once it is confirmed
        bool confirmed = false;
    };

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

    // What a step is worth: false depth removed per good fill lost (a loss under fill_floor counts as
    // fill_floor), so the budget goes to the steps that cost it least
    float value( const candidate & c ) const
    {
        float const gain = _current_stats.false_depth - c.s.false_depth;
        float const loss = _current_stats.good - c.s.good;
        return gain / std::max( loss, _p.fill_floor );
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

    // The loaded preset `share` of the way to High Accuracy (the slider's blend, which never
    // loosens it), keeping any of the single settings the steps have made stricter
    noise_density::depth_settings toward_high_accuracy( float share ) const
    {
        auto d = noise_density::blend( _start, -share );
        for( size_t i = 0; i < TUNED_COUNT; ++i )
        {
            uint32_t const a = tuned_value( d, i ), b = tuned_value( _current, i );
            tuned_value( d, i ) = tuned_higher_is_stricter( i ) ? std::max( a, b ) : std::min( a, b );
        }
        return d;
    }

    void start_round()
    {
        _phase = ROUND;
        _tried.clear();
        _queue.clear();
        if( _rounds >= _p.max_rounds )
        {
            _phase = DONE;
            return;
        }
        for( size_t i = 0; i < TUNED_COUNT; ++i )
            if( can_step( i ) )
            {
                candidate c;
                c.settings = stepped( i );
                c.tuned = int( i );
                _queue.push_back( c );
            }
        if( _p.high_accuracy_step > 0.f && _share < 1.f )
        {
            candidate c;
            c.share = std::min( 1.f, _share + _p.high_accuracy_step );
            c.settings = toward_high_accuracy( c.share );
            if( ! noise_density::same( c.settings, _current ) )
                _queue.push_back( c );
        }
        try_next();
    }

    void try_next()
    {
        if( ! _queue.empty() )
        {
            _trying = _queue.front();
            _queue.erase( _queue.begin() );
            _next = _trying.settings;
            _phase = ROUND;
            ++_measurements;
            return;
        }
        choose();
    }

    // The round is over: keep the step worth the most, once a second measurement holds it up. A
    // runner-up worth nearly as much (close_ratio) is measured again with it, since one measurement
    // alone cannot tell the two apart.
    void choose()
    {
        std::vector< size_t > order;
        for( size_t k = 0; k < _tried.size(); ++k )
            if( passes( _tried[k].s, _current_stats ) )
                order.push_back( k );
        std::stable_sort( order.begin(), order.end(),
                          [this]( size_t a, size_t b ) { return value( _tried[a] ) > value( _tried[b] ); } );
        if( order.empty() )
        {
            _phase = DONE;
            return;
        }
        size_t const best = order.front();
        if( _tried[best].confirmed )
        {
            take( _tried[best] );
            return;
        }
        _confirm.assign( 1, best );
        if( order.size() > 1 && ! _tried[order[1]].confirmed
            && value( _tried[order[1]] ) >= _p.close_ratio * value( _tried[best] ) )
            _confirm.push_back( order[1] );
        _next = _tried[best].settings;
        _phase = CONFIRM;
        ++_measurements;
    }

    void take( const candidate & c )
    {
        _current = c.settings;
        _current_stats = c.s;
        if( c.tuned < 0 )
            _share = c.share;
        ++_rounds;
        start_round();
    }

    params _p;
    noise_density::depth_settings _start, _current, _next;
    stats _baseline, _current_stats, _first;
    phase _phase = BASELINE;
    int _rounds = 0;
    int _measurements = 1;
    float _share = 0.f;  // of the way toward High Accuracy
    std::array< int, TUNED_COUNT > _step = {};
    candidate _trying;
    std::vector< candidate > _queue, _tried;
    std::vector< size_t > _confirm;  // indices into _tried still to measure again, best first
};

}  // namespace false_depth
}  // namespace rs2
