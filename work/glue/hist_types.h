// Saved history formats (previous and open bucket).
// Part of plug_ext.h (namespace plugext), kept in its own file so the host tests compile the same code.
// Only plug_ext.h includes it, with PLUG_GLUE_INSIDE defined; the copy ESPHome includes at file scope is empty.
#ifdef PLUG_GLUE_INSIDE
struct HistBucket {  // format version 1 of the previous image, read once for the conversion
  uint32_t t;
  float kwh;
  float eur;
};
struct HistData {
  uint32_t version;
  HistBucket hours[48];
  HistBucket days[62];
};
#endif  // PLUG_GLUE_INSIDE
