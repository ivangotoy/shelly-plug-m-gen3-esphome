// Saved open buckets of the history.
// Part of plug_ext.h (namespace plugext), kept in its own file so the host tests compile the same code.
// Only plug_ext.h includes it, with PLUG_GLUE_INSIDE defined; the copy ESPHome includes at file scope is empty.
#ifdef PLUG_GLUE_INSIDE
struct HistOpen {
  uint32_t version;
  plogic::Bucket h, d, m;
};
#endif  // PLUG_GLUE_INSIDE
