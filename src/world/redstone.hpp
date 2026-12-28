#pragma once

// Redstone runs on the block overlay like the fluids do: a component that hears about a
// change is queued and re-evaluated, and the state it settles on is written back into the
// world. Nothing is stored per component between ticks except the timers a diode, a button
// and a torch need, so a server restart leaves no half-powered circuit behind.
//
// Power is the 0..15 strength of the game. A source (lever, button, torch, redstone block,
// diode, observer) emits toward the cells it faces, a solid block carries strong power from
// whatever is attached to it, and wire loses one level per block it travels. Consumers -
// lamps, doors, trapdoors and fence gates - look at the power they receive and follow it.
//
// A piston is a consumer that moves the world instead: it pushes the run of blocks in front
// of it, up to the game's twelve, and a slime or honey block on that run drags the blocks it
// holds along. Loose redstone parts break when a piston pushes into them and blocks with a
// block entity never move. A sticky one pulls the same group back. An observer is a source
// that watches the cell it faces and answers a change there with a two tick pulse out of its
// back. A note block answers power rising with its instrument's sound and a click cycles its
// note, a daylight detector reads the sky and the day cycle every twenty ticks, a copper bulb
// flips its light on a rising signal and keeps it while unpowered, and a comparator also reads
// the analog levels the block state itself carries. The tick queue is a ring of due-tick
// buckets so one tick only looks at the jobs whose turn has come.
//
// The implementation is split under redstone/: shared types, the registry table builders,
// the flat state index, the scheduler and the piston resolver each live in their own header,
// and engine.hpp is the simulation that uses them. This header stays the single entry point.

#include "world/redstone/engine.hpp"
