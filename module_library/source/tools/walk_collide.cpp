// walk_collide: the walker (house/walk_collide.h, house/walk_world.cpp). Settings: its world as it starts (geometry,
// doors, curtains, colliders, controls, the vertical law's column names), the map's places and crossings, its roles and
// the curtains it drives (WalkCollideSettings, magic 'WALK').
#include "house/walk_world.cpp"
#include "house/walk_collide.h"
#include "house/row_settings.h"

HOUSE_ROW_PLUGIN(new studio::WalkCollideTool())
