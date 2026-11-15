#pragma once

// The most actors there can be at once, which sizes the lookup of every component. A
// cooked level is for this value, so a change to it needs the levels cooked again.
#ifndef MAX_ACTORS
#define MAX_ACTORS 32768
#endif

// The most component types there can be, which sizes the table that holds them.
#ifndef MAX_COMPONENTS
#define MAX_COMPONENTS 32
#endif

// How many of a component there can be, unless its metadata says otherwise.
#ifndef DEFAULT_COMPONENT_CAPACITY
#define DEFAULT_COMPONENT_CAPACITY 1024
#endif
