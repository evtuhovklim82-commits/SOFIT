#pragma once

#include "PatternDocument.h"

namespace opc {

// Replaces a named formula edge's control while keeping its name and endpoints.
// The rise is the signed distance from the chord midpoint to the curve midpoint.
bool setDraftEdgeRise(PatternDocument& document, qsizetype edge, double riseMm, QString& error,
                      double controlFraction = 0.5);

// Attach matching rectangular fastener outlines to two named, straight edges of
// different pieces. There is one shared length, width, and count per operation.
bool addCoordinatedFasteners(PatternDocument& document, qsizetype first, qsizetype second,
                            int count, double lengthMm, double widthMm, bool reverseSecond, QString& error);

bool addAutomaticDrape(PatternDocument& document, qsizetype first, qsizetype second, int count,
                       const QString& total, bool reverseSecond, QString& error, bool correctCrossings = false);

bool addTAllowanceCorner(PatternDocument& document, qsizetype boundary, qsizetype guide, QString& error);

}
