#pragma once

#include "../sdk/trace.h"

class CTraceFilterWorldOnly final : public CTraceFilter
{
public:
	CTraceFilterWorldOnly() : CTraceFilter(nullptr, 0) {}
	bool ShouldHitEntity(IHandleEntity*, int) override { return false; }
	TraceType GetTraceType() const override { return TraceType::TRACE_WORLD_ONLY; }
};
