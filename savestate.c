/* gameplaySP
 *
 * Copyright (C) 2023 David Guillen Fandos <david@davidgf.net>
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of
 * the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA
 */

#include "common.h"
#include "link_sio.h"

const u8 *state_mem_read_ptr;
u8 *state_mem_write_ptr;

static bool bson_elem_skip(u8 tp, const u8 *val, unsigned rem, unsigned *out_skip)
{
  if (tp == BSON_TYPE_DOC || tp == BSON_TYPE_ARR) {
    unsigned skip;
    if (rem < 5u)
      return false;
    skip = bson_read_u32(val);
    if (skip < 5u || skip > rem)
      return false;
    *out_skip = skip;
    return true;
  }
  if (tp == BSON_TYPE_BIN) {
    unsigned blen;
    if (rem < 5u)
      return false;
    blen = bson_read_u32(val);
    if (blen > rem - 5u)
      return false;
    *out_skip = 5u + blen;
    return true;
  }
  if (tp == BSON_TYPE_INT32) {
    if (rem < 4u)
      return false;
    *out_skip = 4u;
    return true;
  }
  if (tp == BSON_TYPE_STR) {
    unsigned slen;
    if (rem < 4u)
      return false;
    slen = bson_read_u32(val);
    if (slen < 1u || slen > rem - 4u)
      return false;
    *out_skip = 4u + slen;
    return true;
  }
  return false;
}

static bool bson_validate_doc(const u8 *srcp, unsigned max_len, unsigned depth)
{
  unsigned doclen;
  const u8 *p;

  if (!srcp || max_len < 5u || depth > 8u)
    return false;
  doclen = bson_read_u32(srcp);
  if (doclen < 5u || doclen > max_len || srcp[doclen - 1u] != 0u)
    return false;

  p = &srcp[4];
  while ((unsigned)(p - srcp) < doclen - 1u && *p != 0u) {
    u8 tp = *p;
    unsigned off = (unsigned)(p - srcp) + 1u;
    unsigned rem = (doclen - 1u) - off;
    unsigned tlen = 0u;
    unsigned skip = 0u;
    const u8 *val;

    while (tlen < rem && p[1u + tlen] != 0u)
      tlen++;
    if (tlen >= rem)
      return false;
    tlen++;

    val = &p[1u + tlen];
    off = (unsigned)(val - srcp);
    if (off >= doclen - 1u)
      return false;
    rem = (doclen - 1u) - off;
    if (!bson_elem_skip(tp, val, rem, &skip))
      return false;
    if ((tp == BSON_TYPE_DOC || tp == BSON_TYPE_ARR) &&
        !bson_validate_doc(val, skip, depth + 1u))
      return false;
    p = val + skip;
  }
  return (unsigned)(p - srcp) == doclen - 1u && *p == 0u;
}

static const u8 *bson_lookup_key(const u8 *srcp, const char *key, u8 *out_type)
{
  unsigned keyl;
  unsigned doclen;
  const u8 *p;

  if (!srcp || !key)
    return NULL;

  keyl = (unsigned)strlen(key) + 1u;
  doclen = bson_read_u32(srcp);
  if (doclen < 5u)
    return NULL;

  p = &srcp[4];
  while ((unsigned)(p - srcp) < doclen - 1u && *p != 0u) {
    u8 tp = *p;
    unsigned off = (unsigned)(p - srcp) + 1u;
    unsigned rem = (doclen - 1u) - off;
    unsigned tlen = 0u;
    unsigned skip = 0u;
    const u8 *val;

    while (tlen < rem && p[1u + tlen] != 0u)
      tlen++;
    if (tlen >= rem)
      return NULL;
    tlen++;

    val = &p[1u + tlen];
    off = (unsigned)(val - srcp);
    if (off >= doclen - 1u)
      return NULL;
    rem = (doclen - 1u) - off;
    if (!bson_elem_skip(tp, val, rem, &skip))
      return NULL;

    if (keyl == tlen && !memcmp(key, &p[1], tlen)) {
      if (out_type)
        *out_type = tp;
      return val;
    }
    p = val + skip;
  }
  return NULL;
}

bool bson_contains_key(const u8 *srcp, const char *key, u8 keytype)
{
  u8 tp = 0;
  if (!bson_lookup_key(srcp, key, &tp))
    return false;
  return tp == keytype;
}

const u8* bson_find_key(const u8 *srcp, const char *key)
{
  return bson_lookup_key(srcp, key, NULL);
}

bool bson_read_int32(const u8 *srcp, const char *key, u32* value)
{
  const u8* p = srcp ? bson_find_key(srcp, key) : NULL;
  if (!p)
    return false;
  *value = bson_read_u32(p);
  return true;
}

bool bson_read_int32_array(const u8 *srcp, const char *key, u32* value, unsigned cnt)
{
  const u8* p = srcp ? bson_find_key(srcp, key) : NULL;
  if (p) {
    unsigned arrsz = bson_read_u32(p);
    p += 4;
    if (arrsz < 5)
      return false;
    arrsz = (arrsz - 5) >> 3;
    /* Trust the caller's requested count rather than the on-disk array
     * size: a crafted savestate could otherwise overflow the destination
     * buffer by claiming a larger array than the caller allocated. */
    if (arrsz != cnt)
      return false;
    while (arrsz--) {
      p += 4;   // type and name
      *value++ = bson_read_u32(p);
      p += 4;   // value
    }
    return true;
  }
  return false;
}

bool bson_read_bytes(const u8 *srcp, const char *key, void* buffer, unsigned cnt)
{
  const u8* p = srcp ? bson_find_key(srcp, key) : NULL;
  if (p) {
    unsigned bufsz = bson_read_u32(p);
    if (bufsz != cnt)
      return false;

    // Skip byte array type and size
    memcpy(buffer, &p[5], cnt);
    return true;
  }
  return false;
}

bool gba_load_state(const void* src)
{
  u32 i, tmp;
  u8* srcptr = (u8*)src;
  u32 docsize = bson_read_u32(srcptr);
  if (docsize != GBA_STATE_MEM_SIZE ||
      !bson_validate_doc(srcptr, GBA_STATE_MEM_SIZE, 0u))
    return false;

  if (!bson_read_int32(srcptr, "info-magic", &tmp) || tmp != GBA_STATE_MAGIC)
    return false;
  if (!bson_read_int32(srcptr, "info-version", &tmp) || tmp != GBA_STATE_VERSION)
    return false;

  // Validate that the state file makes sense before unconditionally reading it.
  if (!cpu_check_savestate(srcptr) ||
      !input_check_savestate(srcptr) ||
      !main_check_savestate(srcptr) ||
      !memory_check_savestate(srcptr) ||
      !sound_check_savestate(srcptr) ||
      !link_sio_check_savestate(srcptr) ||
      !rfu_check_savestate(srcptr))
     return false;

  if (bson_find_key(srcptr, "link-sio") && bson_find_key(srcptr, "rfu-state"))
     return false;

  if (!(cpu_read_savestate(srcptr) &&
      input_read_savestate(srcptr) &&
      main_read_savestate(srcptr) &&
      memory_read_savestate(srcptr) &&
      sound_read_savestate(srcptr) &&
      link_sio_read_savestate(srcptr) &&
      rfu_read_savestate(srcptr)))
  {
     // TODO: this should not happen if the validation above is accurate.
     return false;
  }

  // Generate converted palette (since it is not saved)
  for(i = 0; i < 512; i++)
  {
     palette_ram_converted[i] = convert_palette(eswap16(palette_ram[i]));
  }

  video_reload_counters();

  // Reset most of the frame state and dynarec state
#ifdef HAVE_DYNAREC
  if (dynarec_enable)
    flush_dynarec_caches();
#endif

  instruction_count = 0;
  reg[OAM_UPDATED] = 1;

  return true;
}

void gba_save_state(void* dst)
{
  u8 *stptr = (u8*)dst;
  u8 *wrptr = (u8*)dst;

  // Initial bson size
  bson_write_u32(wrptr, 0);

  // Add some info fields
  bson_write_int32(wrptr, "info-magic", GBA_STATE_MAGIC);
  bson_write_int32(wrptr, "info-version", GBA_STATE_VERSION);

  wrptr += cpu_write_savestate(wrptr);
  wrptr += input_write_savestate(wrptr);
  wrptr += main_write_savestate(wrptr);
  wrptr += memory_write_savestate(wrptr);
  {
    unsigned used = (unsigned)(wrptr - stptr);
    /* Reserve space for sound base fields (~2.2 KiB) and minimum zpadding. */
    unsigned sound_reserve = 3072u;
    unsigned avail = (GBA_STATE_MEM_SIZE > used + sound_reserve) ?
          (GBA_STATE_MEM_SIZE - used - sound_reserve) : 0u;
    unsigned link_written = 0u;
    if (!rfu_link_is_attached() && serial_mode != SERIAL_MODE_RFU)
      link_written = link_sio_write_savestate(wrptr, avail);
    if (link_written == 0u)
      link_written = rfu_write_savestate(wrptr, avail);
    wrptr += link_written;
  }

  {
    unsigned used = (unsigned)(wrptr - stptr);
    unsigned zpad_overhead = 1 + 9 + 4 + 1 + 1;
    unsigned min_zpad = zpad_overhead + 1u;
    unsigned avail = (GBA_STATE_MEM_SIZE > used + min_zpad) ?
          (GBA_STATE_MEM_SIZE - used - min_zpad) : 0u;
    wrptr += sound_write_savestate(wrptr, avail);
  }

  // The padding space is pushed into a padding field for easy parsing
  {
    unsigned used = (unsigned)(wrptr - stptr);
    unsigned zpad_overhead = 1 + 9 + 4 + 1 + 1;
    if (GBA_STATE_MEM_SIZE >= used + zpad_overhead)
    {
      unsigned padsize = GBA_STATE_MEM_SIZE - used - zpad_overhead;
      *wrptr++ = 0x05;    // Byte array
      bson_write_cstring(wrptr, "zpadding");
      bson_write_u32(wrptr, padsize);
      *wrptr++ = 0;
      memset(wrptr, 0, padsize);
      wrptr += padsize;
    }
  }

  *wrptr++ = 0;

  // Update the doc size  
  bson_write_u32(stptr, wrptr - stptr);
}


