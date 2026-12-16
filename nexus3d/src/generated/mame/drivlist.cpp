#include "emu.h"

#include "drivenum.h"

GAME_EXTERN(___empty);
GAME_EXTERN(acheart);
GAME_EXTERN(acheartf);

game_driver const *const driver_list::s_drivers_sorted[3] =
{
	&GAME_NAME(___empty),
	&GAME_NAME(acheart),
	&GAME_NAME(acheartf),
};

std::size_t const driver_list::s_driver_count = 3;
