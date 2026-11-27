#pragma once

#include <stddef.h>
#include <stdint.h>

#include "bridge_types.h"

struct SparseLedView
{
    const uint16_t *ids;
    const RgbColor *colors;
    size_t count;
};

// Store only non-black pixels, sorted by physical WLED ID. Separate ID and
// color arrays avoid the alignment padding of a struct containing both.
// Capacity depends on the board positions and extra LEDs, not strip length.
template <size_t Capacity>
class SparseLedBuffer
{
public:
    bool set(uint16_t id, RgbColor color)
    {
        const size_t index = lowerBound(id);
        const bool exists = index < count_ && ids_[index] == id;
        if (color.isBlack())
        {
            if (exists)
            {
                for (size_t i = index + 1; i < count_; ++i)
                {
                    ids_[i - 1] = ids_[i];
                    colors_[i - 1] = colors_[i];
                }
                --count_;
            }
            return true;
        }
        if (exists)
        {
            colors_[index] = color;
            return true;
        }
        if (count_ == Capacity) return false;
        for (size_t i = count_; i > index; --i)
        {
            ids_[i] = ids_[i - 1];
            colors_[i] = colors_[i - 1];
        }
        ids_[index] = id;
        colors_[index] = color;
        ++count_;
        return true;
    }

    bool isBlack(uint16_t id) const
    {
        const size_t index = lowerBound(id);
        return index == count_ || ids_[index] != id;
    }

    void clear() { count_ = 0; }
    size_t size() const { return count_; }
    SparseLedView view() const { return {ids_, colors_, count_}; }

private:
    size_t lowerBound(uint16_t id) const
    {
        size_t first = 0, last = count_;
        while (first < last)
        {
            const size_t middle = first + (last - first) / 2;
            if (ids_[middle] < id) first = middle + 1;
            else last = middle;
        }
        return first;
    }

    uint16_t ids_[Capacity];
    RgbColor colors_[Capacity];
    size_t count_ = 0;
};
