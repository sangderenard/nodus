// fields_load: a board's numbers from a file into its table's fields, once after the canvas was loaded (house/board_fields.h).
#include "house/board_fields.h"

HOUSE_ROW_PLUGIN(new studio::machines::BoardFieldsFileRow<true>())
