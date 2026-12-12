#pragma once

namespace brs::hugepages {

// Reserves enough huge pages for RandomX (dataset, cache and one scratchpad per
// thread) by raising the kernel's pool when fewer are free; needs root. With
// use1Gb the dataset's pages come from the 1 GB pool. The original pool sizes
// are saved and put back by restore().
bool reserve(int threads, bool use1Gb);
void restore();

}  // namespace brs::hugepages
