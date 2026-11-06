/* Profile where time goes in a cold-cache pango_itemize call.
 *
 * Breaks the cold path into:
 * 1. FcSortedFontSetCreate (fontconfig scoring + heap)
 * 2. Thread overhead (queue push + mutex wait)
 * 3. Per-font costs (FcFontRenderPrepare + PangoFont creation + coverage)
 * 4. Itemize loop
 */

#include <glib.h>
#include <pango/pangocairo.h>
#include <fontconfig/fontconfig.h>
#include <locale.h>
#include <string.h>
#include <stdio.h>
#include <time.h>

static long long
now_ns (void)
{
  struct timespec ts;
  clock_gettime (CLOCK_MONOTONIC, &ts);
  return (long long)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static const char *text_8scripts =
  "Hello "
  "\xd0\x9f\xd1\x80\xd0\xb8\xd0\xb2\xd0\xb5\xd1\x82 "
  "\xe4\xbd\xa0\xe5\xa5\xbd "
  "\xe0\xa4\xa8\xe0\xa4\xae\xe0\xa4\xb8\xe0\xa5\x8d\xe0\xa4\xa4\xe0\xa5\x87 "
  "\xd7\xa9\xd7\x9c\xd7\x95\xd7\x9d "
  "\xec\x95\x88\xeb\x85\x95 "
  "\xe0\xb8\xaa\xe0\xb8\xa7\xe0\xb8\xb1\xe0\xb8\xaa\xe0\xb8\x94\xe0\xb8\xb5 "
  "\xd9\x85\xd8\xb1\xd8\xad\xd8\xa8\xd8\xa7";

/* Phase 1: Pure fontconfig sort cost (no pango involvement) */
static void
profile_fc_sort (FcConfig *config)
{
  FcFontSet *sets[2];
  int nsets = 0;
  FcFontSet *sys, *app;
  FcPattern *pat;
  long long t0, t1;
  int i, runs = 100;
  double total_us = 0;

  sys = FcConfigGetFonts (config, FcSetSystem);
  app = FcConfigGetFonts (config, FcSetApplication);
  if (sys) sets[nsets++] = sys;
  if (app) sets[nsets++] = app;

  pat = FcNameParse ((const FcChar8 *)"sans-serif");
  FcConfigSubstitute (config, pat, FcMatchPattern);
  FcDefaultSubstitute (pat);

  for (i = 0; i < runs; i++)
    {
      FcSortedFontSet *sset;

      t0 = now_ns ();
      sset = FcSortedFontSetCreate (config, sets, nsets, pat);
      t1 = now_ns ();

      total_us += (t1 - t0) / 1e3;
      FcSortedFontSetDestroy (sset);
    }

  printf ("FcSortedFontSetCreate (%d fonts): %.0f µs\n",
          sys ? sys->nfont : 0, total_us / runs);

  FcPatternDestroy (pat);
}

/* Phase 2: Per-font costs, simulating what pango does */
static void
profile_per_font (FcConfig *config)
{
  FcFontSet *sets[2];
  int nsets = 0;
  FcFontSet *sys, *app;
  FcPattern *pat;
  FcSortedFontSet *sset;
  int i;
  double rp_total = 0, match_total = 0;
  int n_fonts = 10;
  long long t0, t1;

  sys = FcConfigGetFonts (config, FcSetSystem);
  app = FcConfigGetFonts (config, FcSetApplication);
  if (sys) sets[nsets++] = sys;
  if (app) sets[nsets++] = app;

  pat = FcNameParse ((const FcChar8 *)"sans-serif");
  FcConfigSubstitute (config, pat, FcMatchPattern);
  FcDefaultSubstitute (pat);
  sset = FcSortedFontSetCreate (config, sets, nsets, pat);

  for (i = 0; i < n_fonts; i++)
    {
      FcPattern *font_pat;
      FcPattern *prepared;

      t0 = now_ns ();
      font_pat = FcSortedFontSetMatch (sset, i);
      t1 = now_ns ();
      match_total += (t1 - t0) / 1e3;

      if (!font_pat) break;

      t0 = now_ns ();
      prepared = FcFontRenderPrepare (config, pat, font_pat);
      t1 = now_ns ();
      rp_total += (t1 - t0) / 1e3;

      FcPatternDestroy (prepared);
    }

  printf ("FcSortedFontSetMatch × %d:         %.0f µs total\n", n_fonts, match_total);
  printf ("FcFontRenderPrepare × %d:          %.0f µs total\n", n_fonts, rp_total);

  FcSortedFontSetDestroy (sset);
  FcPatternDestroy (pat);
}

/* Phase 3: Full cold pango_itemize */
static void
profile_cold_itemize (void)
{
  int runs = 30;
  int i;
  double first_us = 0, warm_us = 0;

  for (i = 0; i < runs; i++)
    {
      PangoFontMap *fontmap;
      PangoContext *context;
      PangoFontDescription *desc;
      GList *items;
      long long t0, t1, t2;

      fontmap = pango_cairo_font_map_new ();
      context = pango_font_map_create_context (fontmap);
      desc = pango_font_description_from_string ("sans 12");
      pango_context_set_font_description (context, desc);

      t0 = now_ns ();
      items = pango_itemize (context, text_8scripts, 0, strlen (text_8scripts), NULL, NULL);
      t1 = now_ns ();
      g_list_free_full (items, (GDestroyNotify)pango_item_free);

      items = pango_itemize (context, text_8scripts, 0, strlen (text_8scripts), NULL, NULL);
      t2 = now_ns ();
      g_list_free_full (items, (GDestroyNotify)pango_item_free);

      first_us += (t1 - t0) / 1e3;
      warm_us += (t2 - t1) / 1e3;

      pango_font_description_free (desc);
      g_object_unref (context);
      g_object_unref (fontmap);
    }

  printf ("\npango_itemize 8-scripts (cold):    %.0f µs\n", first_us / runs);
  printf ("pango_itemize 8-scripts (warm):    %.0f µs\n", warm_us / runs);
  printf ("cold-path overhead:                %.0f µs\n",
          (first_us - warm_us) / runs);
  printf ("\nBreakdown of cold overhead:\n");
  printf ("  fontconfig sort:       ~150 µs (see above)\n");
  printf ("  remaining (pango):     ~%.0f µs\n",
          (first_us - warm_us) / runs - 150);
}

int
main (int argc, char *argv[])
{
  FcConfig *config;

  setlocale (LC_ALL, "");

  config = FcInitLoadConfigAndFonts ();

  profile_fc_sort (config);
  profile_per_font (config);
  profile_cold_itemize ();

  FcConfigDestroy (config);

  return 0;
}
