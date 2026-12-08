#pragma once

#include "PatternDocument.h"

namespace opc {
using EdgePair = std::array<Entity, 2>;

// Split at the curve parameter t (proportional to length only for a line).
// Transport an arc-length position through a parameter-preserving change of shape.
double transportedArcFraction(const Entity& before, const Entity& after, double fraction);
void transportEdgeMarks(const Entity& before, Entity& after);

enum class SplitMarkPolicy { RejectAtJoin, KeepOnFollowingEdge };
std::optional<EdgePair> splitEdge(const Entity& edge, double t,
                                  SplitMarkPolicy marks = SplitMarkPolicy::RejectAtJoin);

// Join the nearest unambiguous pair of free endpoints in the same piece/layer.
std::optional<EdgePair> joinEdges(const PatternDocument& document, qsizetype first,
                                  qsizetype second, double maxGapMm);

// Align the editable quadratic's handle at its shared endpoint with a reference edge.
std::optional<Entity> tangentCurve(const Entity& reference, const Entity& curve);
std::optional<Entity> tangentCurveBetween(const Entity& first, const Entity& second, const Entity& curve);

// Update a manual point or edge and optionally carry coincident endpoints in its piece and layer.
std::optional<PatternDocument> editGeometry(const PatternDocument& document, qsizetype index,
                                            QPointF a, QPointF b, QPointF control, bool moveConnected);

std::optional<EdgePair> dartLegs(QPointF first, QPointF apex, QPointF second);
}
