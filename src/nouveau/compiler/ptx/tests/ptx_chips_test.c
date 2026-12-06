/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * ptx_chips_test: the SM registry of nvptx-compile (CloudBSD fork, Track
 * #2426).  The rows of every family file must be unique, in ascending order
 * and usable, and the lookup must find every one of them.
 *
 * A plain C program: one line per check, exit status 1 when anything failed.
 */

#include "chips/ptx_chips.h"
#include "ptx_chips_fixture.h"
#include "ptx_test_util.h"

/* The real family of SM 12.x, by the name chips/chips.c lists it. */
extern const struct ptx_chip_family ptx_chip_family_sm12x;

/* Every SM the registry shipped with, and its resident warps. */
static const struct {
   unsigned sm;
   unsigned warps;
} ptx_chips_shipped[] = {
   { PTX_SM(5, 0), 64 },  { PTX_SM(5, 2), 64 },  { PTX_SM(5, 3), 64 },
   { PTX_SM(6, 0), 64 },  { PTX_SM(6, 1), 64 },  { PTX_SM(6, 2), 64 },
   { PTX_SM(7, 0), 64 },  { PTX_SM(7, 2), 64 },  { PTX_SM(7, 5), 32 },
   { PTX_SM(8, 0), 64 },  { PTX_SM(8, 6), 48 },  { PTX_SM(8, 7), 48 },
   { PTX_SM(8, 9), 48 },  { PTX_SM(9, 0), 64 },  { PTX_SM(10, 0), 64 },
   { PTX_SM(10, 1), 48 }, { PTX_SM(10, 3), 64 }, { PTX_SM(11, 0), 48 },
   { PTX_SM(12, 0), 48 }, { PTX_SM(12, 1), 48 },
};

static void
test_default_registry(void)
{
   const struct ptx_chip_registry *reg = &ptx_chip_registry_default;
   const struct ptx_chip *chip;
   unsigned i, count = 0;
   bool shipped = true;
   bool ascending = true, usable = true, round_trip = true;
   unsigned prev = 0;

   for (i = 0; (chip = ptx_chip_at(reg, i)); i++) {
      count++;
      if (chip->sm <= prev)
         ascending = false;
      prev = chip->sm;
      if (chip->max_warps_per_sm != PTX_RESIDENT_WARPS_32 &&
          chip->max_warps_per_sm != PTX_RESIDENT_WARPS_48 &&
          chip->max_warps_per_sm != PTX_RESIDENT_WARPS_64)
         usable = false;
      if (ptx_chip_find(reg, chip->sm) != chip)
         round_trip = false;
   }

   for (i = 0; i < PTX_CHIPS_COUNT(ptx_chips_shipped); i++) {
      chip = ptx_chip_find(reg, ptx_chips_shipped[i].sm);
      if (!chip || chip->max_warps_per_sm != ptx_chips_shipped[i].warps)
         shipped = false;
   }
   check(shipped, "every SM the registry shipped with is there with its warps", "");
   check(ascending, "the SMs are unique and in ascending order", "");
   check(usable, "every SM names a resident warp count of the enum", "");
   check(round_trip, "ptx_chip_find returns the row ptx_chip_at lists", "");
   check(ptx_chip_at(reg, count) == NULL, "ptx_chip_at ends with NULL", "");
   check(ptx_chip_find(reg, PTX_SM(99, 9)) == NULL,
         "an unknown SM is not found", "");
   check(PTX_SM(12, 1) == 121 && PTX_SM(5, 0) == 50 && PTX_SM(10, 0) == 100,
         "PTX_SM is major * 10 + minor", "");
}

/*
 * The made-up family registers like a real one: in a registry beside real
 * families, found by the same lookup, and without any row of the real files
 * changing.
 */
/* The row of the real SM12.x family for an SM, or NULL. */
static const struct ptx_chip *
real_row(unsigned sm)
{
   unsigned i;

   for (i = 0; i < ptx_chip_family_sm12x.nchips; i++) {
      if (ptx_chip_family_sm12x.chips[i].sm == sm)
         return &ptx_chip_family_sm12x.chips[i];
   }
   return NULL;
}

static void
test_fixture_registry(void)
{
   const struct ptx_chip_family *const families[] = {
      &ptx_chip_family_fixture_empty,
      &ptx_chip_family_sm12x,
      &ptx_chip_family_fixture,
      &ptx_chip_family_fixture_shadow,
   };
   const struct ptx_chip_registry reg = {
      .families = families,
      .nfamilies = PTX_CHIPS_COUNT(families),
   };
   const struct ptx_chip_registry none = { .families = NULL, .nfamilies = 0 };
   const struct ptx_chip *chip;
   unsigned count = 0;

   chip = ptx_chip_find(&reg, PTX_FIXTURE_SM_FIRST);
   check(chip && chip->max_warps_per_sm == PTX_RESIDENT_WARPS_48,
         "a made-up SM is found through the registry", "");
   chip = ptx_chip_find(&reg, PTX_FIXTURE_SM_SECOND);
   check(chip && chip->max_warps_per_sm == PTX_RESIDENT_WARPS_64,
         "the second made-up SM is found too", "");

   /* The real family is untouched, and its row wins over a later duplicate. */
   chip = ptx_chip_find(&reg, PTX_FIXTURE_SM_SHADOWED);
   check(chip && chip == real_row(PTX_FIXTURE_SM_SHADOWED),
         "the first family of the list wins over a later duplicate SM", "");

   /* The index walk crosses the empty family and ends after the last row. */
   while (ptx_chip_at(&reg, count))
      count++;
   check(count == ptx_chip_family_sm12x.nchips +
                     ptx_chip_family_fixture.nchips +
                     ptx_chip_family_fixture_shadow.nchips,
         "ptx_chip_at walks every family and skips the empty one", "%u", count);
   check(ptx_chip_at(&reg, 0) == &ptx_chip_family_sm12x.chips[0],
         "the first row of the walk is the first row after the empty family",
         "");

   /* The real registry knows none of it, and an empty one knows nothing. */
   check(ptx_chip_find(&ptx_chip_registry_default,
                       PTX_FIXTURE_SM_FIRST) == NULL,
         "the real registry does not know the made-up SM", "");
   check(ptx_chip_find(&none, PTX_SM(12, 1)) == NULL &&
            ptx_chip_at(&none, 0) == NULL,
         "an empty registry finds nothing", "");
}

int
main(void)
{
   test_default_registry();
   test_fixture_registry();
   printf("%u checks passed, %u failed\n", ok_count, bad_count);
   return bad_count == 0 ? 0 : 1;
}
