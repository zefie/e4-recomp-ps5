// Finds the tempo of a song: where its sound gets louder, in three bands, and which steady beat fits that best.
#include "e4_tempo.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <numbers>
#include <vector>

namespace {

constexpr int kRate = 44100, kHop = 256;
constexpr double kFrames = static_cast<double>(kRate) / kHop;  // a second
constexpr double kSlowest = 70, kFastest = 180;

struct Onsets {
  std::vector<float> all, low;
};

Onsets Find(std::span<const i16> pcm) {
  const size_t frames = pcm.size() / 2 / kHop;
  std::vector<float> energy[3];
  for (auto& band : energy) band.resize(frames);
  // Two one pole filters split it at 150 Hz and 2 kHz.
  const float a = 1 - std::exp(-2 * std::numbers::pi_v<float> * 150 / kRate), b = 1 - std::exp(-2 * std::numbers::pi_v<float> * 2000 / kRate);
  float low = 0, lower = 0, mid = 0;
  for (size_t f = 0; f < frames; ++f) {
    float sum[3] = {};
    for (size_t i = f * kHop; i < (f + 1) * kHop; ++i) {
      const float x = (static_cast<float>(pcm[i * 2]) + static_cast<float>(pcm[i * 2 + 1])) / 65536;
      low += a * (x - low);
      lower += a * (low - lower);
      mid += b * (x - mid);
      sum[0] += lower * lower;
      sum[1] += (mid - low) * (mid - low);
      sum[2] += (x - mid) * (x - mid);
    }
    for (int k = 0; k < 3; ++k) energy[k][f] = std::log(1e-6f + sum[k] / kHop);
  }
  Onsets out{std::vector<float>(frames), std::vector<float>(frames)};
  constexpr size_t kBack = 3;
  for (size_t f = kBack; f < frames; ++f) {
    float rise[3];
    for (int k = 0; k < 3; ++k) rise[k] = std::clamp(energy[k][f] - energy[k][f - kBack], 0.f, 4.f);
    out.low[f] = rise[0];
    out.all[f] = rise[0] + rise[1] + rise[2];
  }
  for (std::vector<float>* v : {&out.all, &out.low}) {  // without its average over a second
    std::vector<double> total(frames + 1);
    for (size_t f = 0; f < frames; ++f) total[f + 1] = total[f] + (*v)[f];
    const size_t half = static_cast<size_t>(kFrames / 2);
    for (size_t f = 0; f < frames; ++f) {
      const size_t from = f > half ? f - half : 0, to = std::min(frames, f + half);
      (*v)[f] = std::max(0.f, (*v)[f] - static_cast<float>((total[to] - total[from]) / static_cast<double>(to - from)));
    }
  }
  return out;
}

/** How well beats at this tempo meet the onsets. The angle tells where they are. */
std::complex<double> Fit(std::span<const float> onsets, double bpm) {
  const std::complex<double> step = std::polar(1., -2 * std::numbers::pi * bpm / 60 / kFrames);
  std::complex<double> turn = 1, sum = 0;
  for (const float value : onsets) {
    sum += turn * static_cast<double>(value);
    turn *= step;
  }
  return sum;
}

}  // namespace

E4Tempo E4FindTempo(std::span<const i16> pcm, double known) {
  E4Tempo result;
  if (known > 0) result.bpm = known;
  const Onsets onsets = Find(pcm);
  const std::span<const float> all = onsets.all, low = onsets.low;
  if (all.size() < static_cast<size_t>(kFrames * 8)) return result;

  if (known <= 0) {
    // In parts, since breaks may move the beat. Then every tempo with its half and quarter beats.
    const size_t part = static_cast<size_t>(kFrames * 10);
    constexpr double kStep = .5;
    std::vector<double> fits(static_cast<size_t>(kFastest * 4 / kStep) + 2);
    for (size_t at = 0; at + part <= all.size(); at += part) {
      for (size_t i = static_cast<size_t>(kSlowest / kStep); i < fits.size(); ++i) fits[i] += std::abs(Fit(all.subspan(at, part), static_cast<double>(i) * kStep));
    }
    double best = 0;
    for (size_t i = static_cast<size_t>(kSlowest / kStep); i <= static_cast<size_t>(kFastest / kStep); ++i) {
      const double octaves = std::log2(static_cast<double>(i) * kStep / 125);
      const double score = (fits[i] + .5 * fits[i * 2] + .25 * fits[i * 4]) * std::exp(-octaves * octaves);
      if (score > best) {
        best = score;
        result.bpm = static_cast<double>(i) * kStep;
      }
    }
    // Over the whole song a small difference adds up, which gives the exact tempo.
    const auto whole = [&](double bpm) { return std::abs(Fit(all, bpm)) + .5 * std::abs(Fit(all, bpm * 2)); };
    const double around = result.bpm;
    best = 0;
    for (double bpm = around - 1; bpm <= around + 1; bpm += .02) {
      if (const double fit = whole(bpm); fit > best) best = fit, result.bpm = bpm;
    }
    const double nearest = std::round(result.bpm);
    if (std::abs(nearest - result.bpm) < .15 && whole(nearest) > best * .95) result.bpm = nearest;
  }

  // The average beat: where in it the sound rises most. The bass drum counts more than the rest.
  const auto strength = [&](std::span<const float> of) {
    double sum = 0;
    for (const float value : of) sum += value;
    return sum > 0 ? std::abs(Fit(of, result.bpm)) / sum : 0;
  };
  const double in_all = strength(all), in_low = strength(low);
  const double beat = 60 / result.bpm;
  constexpr int kBins = 120;
  const auto average = [&](std::span<const float> of) {
    std::vector<double> bins(kBins), smooth(kBins);
    double sum = 0;
    for (size_t f = 0; f < of.size(); ++f) {
      const double at = static_cast<double>(f) / kFrames / beat;
      bins[static_cast<size_t>((at - std::floor(at)) * kBins) % kBins] += static_cast<double>(of[f]);
      sum += static_cast<double>(of[f]);
    }
    const int reach = std::max(1, static_cast<int>(std::lround(.012 / beat * kBins)));  // 12 ms to either side
    for (int i = 0; i < kBins && sum > 0; ++i) {
      for (int k = -reach; k <= reach; ++k) smooth[static_cast<size_t>(i)] += bins[static_cast<size_t>((i + k + kBins) % kBins)] * (reach + 1 - std::abs(k)) / sum / (reach + 1);
    }
    return smooth;
  };
  const std::vector<double> of_low = average(low), of_all = average(all);
  int peak = 0;
  double highest = 0;
  for (int i = 0; i < kBins; ++i) {
    if (const double value = of_low[static_cast<size_t>(i)] + of_all[static_cast<size_t>(i)]; value > highest) highest = value, peak = i;
  }
  // An onset shows in the frame after it began, and for as long as the rise is measured.
  double first = (peak + .5) / kBins * beat - 1.5 / kFrames;
  if (first < 0) first += beat;
  if (beat - first < .025) first = 0;  // the song begins with it
  // Bass between the beats can win. Most files begin on a beat, so half a beat away counts if that is where it is.
  if (std::abs(first - beat / 2) < .015) first = 0;

  // Of four beats the strongest begins the bar.
  double bars[4] = {};
  for (int i = 0;; ++i) {
    const size_t at = static_cast<size_t>((first + i * beat) * kFrames);
    if (at + 6 >= low.size()) break;
    bars[i % 4] += *std::max_element(low.begin() + static_cast<std::ptrdiff_t>(at > 3 ? at - 3 : 0), low.begin() + static_cast<std::ptrdiff_t>(at + 6));
    bars[i % 4] += .5 * *std::max_element(all.begin() + static_cast<std::ptrdiff_t>(at > 3 ? at - 3 : 0), all.begin() + static_cast<std::ptrdiff_t>(at + 6));
  }
  int strongest = 0;
  for (int i = 1; i < 4; ++i) {
    if (bars[i] > bars[strongest] * 1.03) strongest = i;
  }
  result.first_beat = first + strongest * beat;
  result.found = std::max(in_all, in_low) > .05;
  return result;
}
