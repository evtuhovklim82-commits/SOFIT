#pragma once

#include "PatternDocument.h"

namespace opc {
enum class SkirtStyle { Gathered, ALine };

struct SkirtMeasurements {
    double hipMm;
    double lengthMm;
    double hipEaseMm;
    double hemFlareMm;
    double casingMm;
};

std::optional<PatternDocument> draftPullOnSkirt(SkirtStyle style, const SkirtMeasurements& input,
                                              QString* error = nullptr);

struct ApronMeasurements {
    double widthMm;
    double lengthMm;
    double bibWidthMm;
    double bibHeightMm;
    double waistTieLengthMm;
    double neckTieLengthMm;
    double tieWidthMm;
};

std::optional<PatternDocument> draftBibApron(const ApronMeasurements& input, QString* error = nullptr);
struct ShirtCuffMeasurements {
    double wristMm;
    double easeMm;
    double overlapMm;
    double depthMm;
};

std::optional<PatternDocument> draftShirtCuff(const ShirtCuffMeasurements& input,
                                             QString* error = nullptr);

// Two mirrored hood panels. The lower sewing edge of each panel is half
// the measured neckline circumference.
std::optional<PatternDocument> draftTwoPieceHood(double necklineMm, double heightMm, double depthMm,
                                                QString* error = nullptr);

struct PatchPocketMeasurements {
    double widthMm;
    double heightMm;
    double cornerRadiusMm;
    double turnbackMm;
    double flapDepthMm = 0;
};

enum class PatchPocketStyle { Rounded, Square, Pointed, SlantedEntry };

std::optional<PatternDocument> draftPatchPocket(const PatchPocketMeasurements& input,
                                               QString* error = nullptr,
                                               PatchPocketStyle style = PatchPocketStyle::Rounded);

bool addLinkedSeamPocket(PatternDocument& document, qsizetype opening, double depthMm, int notchPairs,
                         QString* error = nullptr);

}
