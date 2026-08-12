/* Title screen and level select for SkyRoads SMS.
 *
 * Both screens share the road video's pattern range (64..447), which is safe
 * because start_level() reloads every road tile it needs when a level begins.
 * The font sits at 448..511, above anything the road touches, so text can be
 * drawn at any time without a reload.
 */
#ifndef MENU_H
#define MENU_H

/* Runs the title screen, then the level-select grid.
 * Returns the level the player chose (0-based). */
unsigned int menu_run(void);

#endif
