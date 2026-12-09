#pragma once

// Medição com Tracy, só em builds com NAAR_PROFILE=ON (seção 2).
// Sem NAAR_PROFILE as macros não geram código.

#ifndef NAAR_PROFILE
#define NAAR_PROFILE 0
#endif

#if NAAR_PROFILE
#include <tracy/Tracy.hpp>
#define NAAR_ZONE ZoneScoped
#define NAAR_ZONE_NAMED(name) ZoneScopedN(name)
#define NAAR_FRAME_MARK FrameMark
#else
#define NAAR_ZONE ((void)0)
#define NAAR_ZONE_NAMED(name) ((void)0)
#define NAAR_FRAME_MARK ((void)0)
#endif
