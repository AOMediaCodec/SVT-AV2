#!/usr/bin/env python3
# Copyright(c) 2026 Meta Platforms, Inc. and affiliates.
#
# This source code is subject to the terms of the BSD 2 Clause License and
# the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
# was not distributed with this source code in the LICENSE file, you can
# obtain it at https://www.aomedia.org/license/software-license. If the
# Alliance for Open Media Patent License 1.0 was not distributed with this
# source code in the PATENTS file, you can obtain it at
# https://www.aomedia.org/license/patent-license.
"""Shared helpers of the multi-view stream tools in this directory.

* OBU parsing reuses obu_list.py (leb128() and the OBU type names) and adds
  bounds checks, temporal-unit (TU) and frame-unit grouping.
* BitReader follows the bit reader of the AV2 v1.0.0 reference decoder
  (literal, uvlc, rice-golomb, leb128, inverse signed and quniform reads).
* parse_sequence_header() transcribes read_sequence_header_obu() of
  av2/decoder/obu.c and the decodeframe.c helpers it calls, to the end of the
  OBU (all tool groups, sequence tile info, film grain flag, extension,
  trailing bits).
* parse_lcr() transcribes av2/decoder/obu_lcr.c (local and global LCR,
  extension flag, trailing bits); write_local_lcr() follows the local branch
  of av2/encoder/bitstream_lcr.c with the values SVT-AV2 writes.
* Level table (av2/common/level.c), SVT's set_bitstream_level_tier() (the
  level of a single-view stream) and the level selection of multi-view
  streams.
* YUV helpers (frame size, per-frame iteration) and a numpy import that also
  works under `python3 -I` (which hides the user site-packages).
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from obu_list import NAMES, leb128  # noqa: E402  (reuse the OBU lister parsing)

# ----------------------------------------------------------------------------
# OBU types (obu_type of the OBU header)
OBU_SEQUENCE_HEADER = 1
OBU_TEMPORAL_DELIMITER = 2
OBU_MULTI_FRAME_HEADER = 3
OBU_CLOSED_LOOP_KEY = 4
OBU_OPEN_LOOP_KEY = 5
OBU_LEADING_TILE_GROUP = 6
OBU_REGULAR_TILE_GROUP = 7
OBU_METADATA_SHORT = 8
OBU_METADATA_GROUP = 9
OBU_SWITCH = 10
OBU_LEADING_SEF = 11
OBU_REGULAR_SEF = 12
OBU_LEADING_TIP = 13
OBU_REGULAR_TIP = 14
OBU_BUFFER_REMOVAL_TIMING = 15
OBU_LAYER_CONFIGURATION_RECORD = 16
OBU_ATLAS_SEGMENT = 17
OBU_OPERATING_POINT_SET = 18
OBU_BRIDGE_FRAME = 19
OBU_MULTI_STREAM_DECODER_OPERATION = 20
OBU_RAS_FRAME = 21
OBU_QUANTIZATION_MATRIX = 22
OBU_FILM_GRAIN_MODEL = 23
OBU_CONTENT_INTERPRETATION = 24
OBU_PADDING = 25

GLOBAL_XLAYER_ID = 31
# av2/common/obu_util.h
SINGLE_TILE_VCL = {OBU_REGULAR_SEF, OBU_LEADING_SEF, OBU_REGULAR_TIP, OBU_LEADING_TIP,
                   OBU_BRIDGE_FRAME}
MULTI_TILE_VCL = {OBU_REGULAR_TILE_GROUP, OBU_LEADING_TILE_GROUP, OBU_SWITCH, OBU_RAS_FRAME,
                  OBU_CLOSED_LOOP_KEY, OBU_OPEN_LOOP_KEY}
VCL_TYPES = SINGLE_TILE_VCL | MULTI_TILE_VCL
METADATA_TYPES = {OBU_METADATA_SHORT, OBU_METADATA_GROUP}


def obu_name(t):
    return NAMES.get(t, "RSV%d" % t)


class Obu(object):
    __slots__ = ("index", "offset", "size_len", "obu_size", "ext", "type", "tlayer", "mlayer",
                 "xlayer", "hdr_len", "raw", "payload", "first_tg")

    @property
    def name(self):
        return obu_name(self.type)

    @property
    def is_vcl(self):
        return self.type in VCL_TYPES

    @property
    def total_len(self):  # size field + header + payload
        return self.size_len + self.obu_size

    def header_bytes(self):
        return self.raw[self.size_len:self.size_len + self.hdr_len]

    def __repr__(self):
        return "%s(ext=%d m%d x%d t%d %dB @%d)" % (self.name, self.ext, self.mlayer, self.xlayer,
                                                 self.tlayer, self.total_len, self.offset)


def parse_obu_header(hdr):
    """obu_util.c read_obu_header() on 1 or 2 header bytes -> dict."""
    h = hdr[0]
    d = dict(ext=h >> 7, type=(h >> 2) & 31, tlayer=h & 3, hdr_len=1)
    if d["ext"]:
        if len(hdr) < 2:
            raise ValueError("extension flag set but no extension byte")
        e = hdr[1]
        d.update(mlayer=e >> 5, xlayer=e & 31, hdr_len=2)
    else:
        d.update(mlayer=0, xlayer=GLOBAL_XLAYER_ID if d["type"] in (
            OBU_TEMPORAL_DELIMITER, OBU_MULTI_STREAM_DECODER_OPERATION) else 0)
    return d


def write_obu_header(obu_type, tlayer, mlayer, xlayer=0):
    """The OBU header SVT-AV2 writes (write_obu_header_avm() of avm_bitstream.c):
    byte0 = ext|type(5)|tlayer(2); extension byte (mlayer<<5|xlayer) when it is
    non-zero and the type is not TD/MSDO."""
    ext_val = (mlayer << 5) | xlayer
    ext = 1 if (ext_val != 0 and obu_type not in (OBU_TEMPORAL_DELIMITER,
                                                  OBU_MULTI_STREAM_DECODER_OPERATION)) else 0
    b = bytes([(ext << 7) | (obu_type << 2) | tlayer])
    return b + bytes([ext_val]) if ext else b


def leb128_encode(v):
    out = bytearray()
    while True:
        x = v & 0x7F
        v >>= 7
        out.append(x | (0x80 if v else 0))
        if not v:
            return bytes(out)


MAX_LEB128_BYTES = 8  # the longest leb128 the decoder reads
MAX_LEB128_VALUE = 0xFFFFFFFF  # the decoder rejects an obu_size above UINT32_MAX


def read_obu_size(data, i):
    """obu_size at byte i with the decoder's limits (at most 8 bytes, value <=
    UINT32_MAX). Returns (value, next index); raises ValueError."""
    k = i
    while k < len(data) and k - i < MAX_LEB128_BYTES and data[k] & 0x80:
        k += 1
    if k >= len(data):
        raise ValueError("truncated obu_size field at byte %d" % i)
    if k - i >= MAX_LEB128_BYTES:
        raise ValueError("obu_size leb128 at byte %d is longer than %d bytes (the decoder "
                         "rejects it)" % (i, MAX_LEB128_BYTES))
    sz, j = leb128(data, i)  # obu_list.leb128 (terminator known to be within 8 bytes)
    if sz > MAX_LEB128_VALUE:
        raise ValueError("obu_size %d at byte %d exceeds UINT32_MAX (the decoder rejects it)"
                         % (sz, i))
    return sz, j


def parse_obus(data):
    """Section-5 OBUs: obu_size (leb128, includes the header) then the header.
    Returns (list of Obu, list of error strings). Stops at the first framing error."""
    obus, errors = [], []
    i, n = 0, len(data)
    while i < n:
        try:
            sz, j = read_obu_size(data, i)
        except ValueError as e:
            errors.append(str(e))
            break
        if j >= n or sz < 1:
            errors.append("empty or truncated OBU at byte %d (obu_size=%d)" % (i, sz))
            break
        if j + sz > n:
            errors.append("OBU at byte %d overruns the file (obu_size=%d, %d bytes left)"
                          % (i, sz, n - j))
            break
        try:
            h = parse_obu_header(data[j:j + min(sz, 2)])
        except ValueError as e:
            errors.append("OBU at byte %d: %s" % (i, e))
            break
        if sz < h["hdr_len"]:  # the decoder rejects an obu_size below the header size
            errors.append("OBU at byte %d: obu_size %d < header size %d" % (i, sz, h["hdr_len"]))
            break
        o = Obu()
        o.index, o.offset, o.size_len, o.obu_size = len(obus), i, j - i, sz
        o.ext, o.type, o.tlayer = h["ext"], h["type"], h["tlayer"]
        o.mlayer, o.xlayer, o.hdr_len = h["mlayer"], h["xlayer"], h["hdr_len"]
        o.raw = bytes(data[i:j + sz])
        o.payload = o.raw[o.size_len + o.hdr_len:]
        if o.type in SINGLE_TILE_VCL:
            o.first_tg = 1
        elif o.type in MULTI_TILE_VCL:
            # av2_read_tilegroup_header(): first payload bit = is_first_tile_group
            o.first_tg = (o.payload[0] >> 7) if o.payload else -1
        else:
            o.first_tg = -1
        if o.type == OBU_TEMPORAL_DELIMITER and o.xlayer != GLOBAL_XLAYER_ID:
            errors.append("TD at byte %d has xlayer %d (must be 31: no extension)" % (i, o.xlayer))
        obus.append(o)
        i = j + sz
    return obus, errors


class FrameUnit(object):
    """One coded frame: a VCL OBU starting a frame (is_first_tile_group == 1 or a
    single-tile VCL type) plus its continuation tile groups."""
    __slots__ = ("obus", "errors")

    def __init__(self, first):
        self.obus = [first]
        self.errors = []

    @property
    def mlayer(self):
        return self.obus[0].mlayer

    @property
    def type(self):
        return self.obus[0].type

    @property
    def nbytes(self):
        return sum(o.total_len for o in self.obus)


class TU(object):
    __slots__ = ("index", "obus", "offset", "nbytes", "frames", "first_vcl", "has_td")

    def __init__(self, index, obus, has_td):
        self.index, self.obus, self.has_td = index, obus, has_td
        self.offset = obus[0].offset
        self.nbytes = sum(o.total_len for o in obus)
        self.first_vcl = next((o for o in obus if o.is_vcl), None)
        self.frames = []
        cur = None
        for o in obus:
            if not o.is_vcl:
                continue
            if cur is None or o.first_tg == 1:
                cur = FrameUnit(o)
                self.frames.append(cur)
                if o.first_tg != 1:
                    cur.errors.append("first VCL OBU of a frame has is_first_tile_group=%d"
                                      % o.first_tg)
            else:
                if o.mlayer != cur.mlayer or o.type != cur.type:
                    cur.errors.append("continuation %r differs from frame start %r"
                                      % (o, cur.obus[0]))
                cur.obus.append(o)

    @property
    def is_key(self):
        """A key TU is a TU whose first VCL OBU is a CLK."""
        return self.first_vcl is not None and self.first_vcl.type == OBU_CLOSED_LOOP_KEY


def split_tus(obus):
    """Group OBUs into TUs at every TD. OBUs before the first TD (non-conformant)
    are returned as a separate list."""
    pre, tus, cur = [], [], None
    for o in obus:
        if o.type == OBU_TEMPORAL_DELIMITER:
            if cur:
                tus.append(TU(len(tus), cur, True))
            cur = [o]
        elif cur is None:
            pre.append(o)
        else:
            cur.append(o)
    if cur:
        tus.append(TU(len(tus), cur, True))
    return pre, tus


def read_stream(path):
    with open(path, "rb") as f:
        data = f.read()
    obus, errors = parse_obus(data)
    pre, tus = split_tus(obus)
    return data, obus, errors, pre, tus


def stream_info(path):
    """(TU count, SH bit depth, SH max frame size) of a Section-5 stream, for checking a
    decode of it. Raises ValueError when the stream does not parse or has no decodable
    sequence header."""
    data, obus, errors, pre, tus = read_stream(path)
    sh = [o for o in obus if o.type == OBU_SEQUENCE_HEADER]
    if errors or pre or not tus or not sh:
        raise ValueError("%s: %s" % (path, "; ".join(errors) or
                                     ("OBUs before the first TD" if pre else "no TUs or no SH")))
    try:
        d = parse_sequence_header(sh[0].payload)
    except BitstreamError as e:
        raise ValueError("%s: SH decode error: %s" % (path, e))
    return len(tus), d["bit_depth"], (d["max_frame_width"], d["max_frame_height"])


# ----------------------------------------------------------------------------
# Bit reader (as the bit reader of the reference decoder)
class BitstreamError(Exception):
    pass


def get_msb(n):
    return n.bit_length() - 1


def ceil_log2(n):  # 0 for n < 2
    return 0 if n < 2 else get_msb(n - 1) + 1


class BitReader(object):
    def __init__(self, data, what="payload"):
        self.data = data
        self.pos = 0
        self.nbits = 8 * len(data)
        self.what = what

    def bit(self):
        if self.pos >= self.nbits:
            raise BitstreamError("%s truncated at bit %d (%d bytes)" % (self.what, self.pos,
                                                                       len(self.data)))
        b = (self.data[self.pos >> 3] >> (7 - (self.pos & 7))) & 1
        self.pos += 1
        return b

    def f(self, n):  # n-bit literal
        v = 0
        for _ in range(n):
            v = (v << 1) | self.bit()
        return v

    def uvlc(self):  # leading zeros, a one, then as many bits
        lz = 0
        while lz < 32 and not self.bit():
            lz += 1
        if lz == 32:
            raise BitstreamError("uvlc with 32 leading zeros at bit %d" % self.pos)
        return (1 << lz) - 1 + self.f(lz)

    def rice_golomb(self, k):
        q = 0
        while q < 32 and self.bit():
            q += 1
        if q == 32:
            raise BitstreamError("rice-golomb quotient >= 32 at bit %d" % self.pos)
        return q * (1 << k) + self.f(k)

    def uleb(self):  # leb128()
        if self.pos % 8:
            raise BitstreamError("leb128() not byte aligned at bit %d" % self.pos)
        v = 0
        for i in range(8):
            b = self.f(8)
            v |= (b & 0x7F) << (7 * i)
            if not b & 0x80:
                return v
        raise BitstreamError("leb128() longer than 8 bytes")

    def inv_signed(self, bits):  # inverse signed literal
        v = self.f(bits + 1)
        return v - (1 << (bits + 1)) if v >> bits else v

    def quniform(self, n):  # quasi-uniform value in [0, n)
        if n <= 1:
            return 0
        l = get_msb(n) + 1
        m = (1 << l) - n
        v = self.f(l - 1)
        return v if v < m else (v << 1) - m + self.bit()

    def align_zero(self):
        """Read the byte-alignment bits; returns their value (0 when conformant)."""
        return self.f((8 - self.pos % 8) % 8)

    def trailing_bits(self):
        """av2_check_trailing_bits(): returns (ok, extra_bytes, extra_nonzero)."""
        nb = 8 - self.pos % 8
        if self.pos + nb > self.nbits:
            return False, 0, False
        t = self.f(nb)
        ok = t == (1 << (nb - 1))
        rest = self.data[self.pos >> 3:]
        return ok, len(rest), any(rest)


def obu_trailing_bits_count(payload):
    """av1_get_obu_trailing_bits_count(): bits from the trailing one bit to the end."""
    i = len(payload) - 1
    while i >= 0 and payload[i] == 0:
        i -= 1
    if i < 0:
        return -1
    b = payload[i]
    tz = (b & -b).bit_length() - 1
    return (len(payload) - 1 - i) * 8 + tz + 1


def obu_extension_bits(payload, bits_before_ext, what):
    """decodeframe.c read_obu_extension_bits(): number of extension data bits after the
    extension flag (total - bits before the flag - 1 - trailing bits). Raises
    BitstreamError where the decoder does (no trailing bits / no room for them)."""
    nt = obu_trailing_bits_count(payload)
    if nt < 0 or 8 * len(payload) - bits_before_ext - 1 < nt:
        raise BitstreamError("%s: trailing bits are not found when extension data is present"
                             % what)
    return 8 * len(payload) - bits_before_ext - 1 - nt


# ----------------------------------------------------------------------------
# Sequence header (obu.c read_sequence_header_obu + decodeframe.c helpers)
PROFILE_NAMES = {0: "MAIN_420_10_IP0", 1: "MAIN_420_10_IP1", 2: "MAIN_420_10_IP2",
                 3: "MAIN_422_10_IP1", 4: "MAIN_444_10_IP1", 31: "CONFIGURABLE"}
# annexA.c seq_profile_max_mlayer_cnt (31 -> MAX_NUM_MLAYERS)
PROFILE_MAX_MLAYERS = {0: 1, 1: 2, 2: 3, 3: 2, 4: 2, 31: 8}
CHROMA_NAMES = {0: "420", 1: "400", 2: "444", 3: "422"}  # blockd.h CHROMA_FORMAT_*
BITDEPTH_FROM_IDX = [10, 8, 12]  # av2_get_bitdepth_from_index
SEQ_LEVELS = 22
SEQ_LEVEL_MAX = 31
MAXQ = 255 + 4 * 24  # quant_common.h
SEG_FEATURE_MAX = [MAXQ, 0, 0]
SEG_FEATURE_SIGNED = [1, 0, 0]


def profile_interop_errors(sh):
    """annexA.c av2_check_profile_interop_conformance(), which read_sequence_header_obu()
    runs (a failure makes the decoder reject the SH)."""
    p, cf = sh["seq_profile_idc"], sh["chroma_format_idc"]
    out = []
    if sh["bit_depth"] not in (8, 10):
        out.append("bit depth %d (all profiles allow 8/10 only)" % sh["bit_depth"])
    if p not in PROFILE_MAX_MLAYERS:
        out.append("reserved profile %d" % p)
        return out
    allowed = {0: (0, 1), 1: (0, 1), 2: (0, 1), 3: (0, 1, 3), 4: (0, 1, 2)}.get(p)
    if allowed is not None and cf not in allowed:
        out.append("profile %d does not allow chroma format %s" % (p, CHROMA_NAMES[cf]))
    if sh["seq_max_mlayer_cnt"] > PROFILE_MAX_MLAYERS[p]:
        out.append("seq_max_mlayer_cnt %d > %d allowed by profile %d" % (
            sh["seq_max_mlayer_cnt"], PROFILE_MAX_MLAYERS[p], p))
    return out


def parse_sequence_header(payload):
    """Decode the complete SH payload: every field of read_sequence_header_obu() and
    av2_read_sequence_header(), the extension and the trailing bits. Returns a dict
    (decoder field names; 'trailing_ok', 'extra_bytes', 'extra_nonzero' describe the
    end of the OBU); raises BitstreamError where the decoder's reader errors out
    (truncation, invalid values). The profile interoperability check the decoder also
    runs is profile_interop_errors()."""
    r = BitReader(payload, "sequence header")
    sh = {}
    pos = sh["_bitpos"] = {}  # payload bit offsets of fixed-width fields (for patching)
    sh["seq_header_id"] = r.uvlc()
    if sh["seq_header_id"] >= 16:  # MAX_SEQ_NUM
        raise BitstreamError("seq_header_id %d >= MAX_SEQ_NUM" % sh["seq_header_id"])
    pos["seq_profile_idc"] = r.pos
    sh["seq_profile_idc"] = r.f(5)
    single = sh["single_picture_header_flag"] = r.f(1)
    pos["seq_max_level_idx"] = r.pos
    lvl = sh["seq_max_level_idx"] = r.f(5)
    if not (lvl == SEQ_LEVEL_MAX or lvl < SEQ_LEVELS):
        raise BitstreamError("invalid seq_max_level_idx %d" % lvl)
    sh["seq_tier"] = r.f(1) if (lvl >= 4 and not single) else 0
    # av2_read_chroma_format_bitdepth
    cf = sh["chroma_format_idc"] = r.uvlc()
    if cf not in CHROMA_NAMES:
        raise BitstreamError("invalid chroma_format_idc %d" % cf)
    bdi = sh["bitdepth_lut_idx"] = r.uvlc()
    if bdi >= len(BITDEPTH_FROM_IDX):
        raise BitstreamError("invalid bitdepth_lut_idx %d" % bdi)
    sh["bit_depth"] = BITDEPTH_FROM_IDX[bdi]
    mono = cf == 1
    if single:
        sh.update(seq_lcr_id=0, still_picture=1, max_tlayer_id=0, max_mlayer_id=0,
                  seq_max_mlayer_cnt=1, monotonic_output_order_flag=1)
    else:
        pos["seq_lcr_id"] = r.pos
        sh["seq_lcr_id"] = r.f(3)
        sh["still_picture"] = r.f(1)
        sh["max_tlayer_id"] = r.f(2)
        mm = sh["max_mlayer_id"] = r.f(3)
        if mm > 0:
            n = ceil_log2(mm + 1)
            cm1 = r.f(n)
            sh["seq_max_mlayer_cnt_minus_1_bits"] = n
            if cm1 > mm:
                raise BitstreamError("seq_max_mlayer_cnt_minus_1 %d > max_mlayer_id %d" % (cm1, mm))
            sh["seq_max_mlayer_cnt"] = cm1 + 1
        else:
            sh["seq_max_mlayer_cnt"] = 1
        sh["monotonic_output_order_flag"] = r.f(1)
    nbw = sh["num_bits_width"] = r.f(4) + 1
    nbh = sh["num_bits_height"] = r.f(4) + 1
    pos["max_frame_width"] = r.pos
    sh["max_frame_width"] = r.f(nbw) + 1
    pos["max_frame_height"] = r.pos
    sh["max_frame_height"] = r.f(nbh) + 1
    sh["conf_win_enabled_flag"] = r.f(1)
    sh["conf_win"] = [r.uvlc() for _ in range(4)] if sh["conf_win_enabled_flag"] else [0] * 4
    if single:  # no display / decoder model syntax
        sh.update(seq_max_display_model_info_present_flag=0,
                  seq_max_initial_display_delay_minus_1=17, decoder_model_info_present_flag=0)
    else:
        pos["seq_max_display_model_info_present_flag"] = r.pos
        dmi = sh["seq_max_display_model_info_present_flag"] = r.f(1)
        sh["seq_max_initial_display_delay_minus_1"] = r.f(4) if dmi else 17  # BUFFER_POOL_MAX_SIZE-1
        dm = sh["decoder_model_info_present_flag"] = r.f(1)
        sh.update(num_units_in_decoding_tick=1, seq_max_decoder_model_present_flag=0,
                  seq_max_decoder_buffer_delay=70000, seq_max_encoder_buffer_delay=20000,
                  seq_max_low_delay_mode_flag=0)
        if dm:
            sh["num_units_in_decoding_tick"] = r.f(32)
            sh["seq_max_decoder_model_present_flag"] = r.f(1)
            if sh["seq_max_decoder_model_present_flag"]:
                sh["seq_max_decoder_buffer_delay"] = r.uvlc()
                sh["seq_max_encoder_buffer_delay"] = r.uvlc()
                sh["seq_max_low_delay_mode_flag"] = r.f(1)
    mm, mt = sh["max_mlayer_id"], sh["max_tlayer_id"]
    # setup_default_embedded_layer_dependency_structure: lower-triangular incl. self
    dmap = [[1 if ref <= cur else 0 for ref in range(8)] if cur <= mm else [0] * 8
            for cur in range(8)]
    sh["mlayer_dependency_present_flag"] = 0
    if mm > 0:
        sh["mlayer_dependency_present_flag"] = r.f(1)
        if sh["mlayer_dependency_present_flag"]:
            for cur in range(1, mm + 1):
                for ref in range(cur, -1, -1):
                    dmap[cur][ref] = r.f(1)
    sh["mlayer_dependency_map"] = [row[:mm + 1] for row in dmap[:mm + 1]]
    # setup_default_temporal_layer_dependency_structure: lower-triangular per mlayer
    tmap = [[[1 if rt <= ct else 0 for rt in range(mt + 1)] for ct in range(mt + 1)]
            for _ in range(mm + 1)]
    sh["tlayer_dependency_present_flag"] = 0
    sh["multi_tlayer_dependency_map_present_flag"] = 0
    if mt > 0:
        sh["tlayer_dependency_present_flag"] = r.f(1)
        if sh["tlayer_dependency_present_flag"]:
            multi = r.f(1) if mm > 0 else 0
            sh["multi_tlayer_dependency_map_present_flag"] = multi
            for cm in range(mm + 1):  # av2_read_tlayer_dependency_info
                for ct in range(1, mt + 1):
                    for rt in range(ct, -1, -1):
                        tmap[cm][ct][rt] = r.f(1) if (multi or cm == 0) else tmap[0][ct][rt]
    sh["tlayer_dependency_map"] = tmap
    if sh["conf_win_enabled_flag"]:  # av2_validate_seq_conformance_window
        cw = sh["conf_win"]
        if (cw[0] >= sh["max_frame_width"] or cw[1] >= sh["max_frame_width"] or
                cw[2] >= sh["max_frame_height"] or cw[3] >= sh["max_frame_height"]):
            raise BitstreamError("conformance window offsets %s exceed %dx%d" % (
                cw, sh["max_frame_width"], sh["max_frame_height"]))
    sh["dependency_info_end_bit"] = r.pos
    # av2_read_sequence_header(): partition group (setup_seq_sb_size first)
    idx = 0
    if not r.f(1):
        idx = 1
        if not r.f(1):
            idx = 2
    sh["sb_size"] = (256, 128, 64)[idx]
    sdp = sh["enable_sdp"] = 0 if mono else r.f(1)
    sh["enable_extended_sdp"] = r.f(1) if (sdp and not single) else 0
    ext = sh["enable_ext_partitions"] = r.f(1)
    sh["enable_uneven_4way_partitions"] = r.f(1) if ext else 0
    sh["max_pb_aspect_ratio_log2_m1"] = r.f(1) if r.f(1) else 2
    # segment group
    sh["enable_ext_seg"] = r.f(1)
    sh["seq_seg_info_present_flag"] = r.f(1)
    if sh["seq_seg_info_present_flag"]:  # read_seg_syntax_info
        sh["allow_seg_info_change"] = r.f(1)
        feats = []
        for _ in range(16 if sh["enable_ext_seg"] else 8):
            mask, vals = 0, []
            for j in range(3):
                if r.f(1):
                    mask |= 1 << j
                    ub = get_msb(SEG_FEATURE_MAX[j]) + 1 if SEG_FEATURE_MAX[j] > 0 else 0
                    v = r.inv_signed(ub) if SEG_FEATURE_SIGNED[j] else r.f(ub)
                    vals.append(max(-SEG_FEATURE_MAX[j], min(SEG_FEATURE_MAX[j], v)))
            feats.append((mask, vals))
        sh["seg_features"] = feats
    # intra group
    for k in ("enable_intra_dip", "enable_intra_edge_filter", "enable_mrls", "enable_cfl_intra"):
        sh[k] = r.f(1)
    sh["cfl_ds_filter_index"] = 0 if mono else r.f(2)
    sh["enable_mhccp"] = r.f(1)
    sh["enable_ibp"] = r.f(1)
    # inter group
    if single:
        sh.update(motion_modes=[0] * 4, seq_frame_motion_modes_present_flag=0,
                  enable_six_param_warp_delta=0, enable_masked_compound=0,
                  enable_ref_frame_mvs=0, reduced_ref_frame_mvs_mode=0, order_hint_bits=0)
    else:
        modes = [r.f(1) for _ in range(4)]  # INTERINTRA, WARP_CAUSAL, WARP_DELTA, WARP_EXTEND
        sh["motion_modes"] = modes
        sh["seq_frame_motion_modes_present_flag"] = r.f(1) if any(modes) else 0
        sh["enable_six_param_warp_delta"] = r.f(1) if modes[2] else 0
        sh["enable_masked_compound"] = r.f(1)
        mvs = sh["enable_ref_frame_mvs"] = r.f(1)
        sh["reduced_ref_frame_mvs_mode"] = r.f(1) if mvs else 0
        sh["order_hint_bits"] = r.f(4) + 1
    sh["enable_refmvbank"] = r.f(1)
    if r.f(1):
        sh["enable_drl_reorder"] = "disabled"
    else:
        sh["enable_drl_reorder"] = "constraint" if r.f(1) else "always"
    if single:
        sh["enable_explicit_ref_frame_map"] = 0
        sh["ref_frames"] = 2
        sh["number_of_bits_for_lt_frame_id"] = 0
        sh["def_max_drl_bits"] = MIN_MAX_DRL_BITS
        sh["allow_frame_max_drl_bits"] = 0
    else:
        sh["enable_explicit_ref_frame_map"] = r.f(1)
        sh["ref_frames_present"] = r.f(1)
        sh["ref_frames"] = r.f(4) + 1 if sh["ref_frames_present"] else 8
        sh["number_of_bits_for_lt_frame_id"] = r.f(3)
        sh["def_max_drl_bits"] = r.quniform(MAX_MAX_DRL_BITS - MIN_MAX_DRL_BITS + 1) + \
            MIN_MAX_DRL_BITS
        sh["allow_frame_max_drl_bits"] = r.f(1)
    sh["ref_frames_log2"] = ceil_log2(sh["ref_frames"])
    sh["ref_frames_end_bit"] = r.pos
    _read_sh_tail(r, sh, single, mono)
    sh["parsed_bits"] = r.pos
    return sh


# decodeframe.c / enums.h constants used by the rest of the SH
MIN_MAX_DRL_BITS, MAX_MAX_DRL_BITS = 1, 6 - 1  # MAX_REF_MV_STACK_SIZE - 1
MIN_MAX_IBC_DRL_BITS, MAX_MAX_IBC_DRL_BITS = 1, 4 - 1  # MAX_REF_BV_STACK_SIZE - 1
DELTA_DCQUANT_BITS = 5
DELTA_DCQUANT_MIN = (1 << (DELTA_DCQUANT_BITS - 2)) - (1 << DELTA_DCQUANT_BITS) + 1  # -23
RESTORE_SWITCHABLE_TYPES = 3  # RESTORE_NONE, PC_WIENER, WIENER_NONSEP
DEF_UV_LR_TOOLS_DISABLE_MASK = 1 << 1  # 1 << RESTORE_PC_WIENER
MAX_TILE_COLS = MAX_TILE_ROWS = 64
MAX_TILE_WIDTH = 4096
MAX_TILE_AREA = 4096 * 2304
# tile_common.h av2_tile_{width,area}_scaling_factor[tier][level] (levels 0..21)
TILE_WIDTH_SCALE = ([4] * 18 + [8] * 4, [4] * 14 + [8] * 4 + [16] * 4)
TILE_AREA_SCALE = ([4] * 14 + [8] * 4 + [16] * 4, [4] * 14 + [16] * 4 + [32] * 4)


def _tile_log2(blk, target):  # tile_common.h tile_log2()
    k = 0
    while (blk << k) < target:
        k += 1
    return k


def _align_pow2(v, n):
    return (v + (1 << n) - 1) & ~((1 << n) - 1)


def _read_sequence_tile_info(r, sh):
    """read_sequence_tile_info(): av2_get_seq_tile_limits() + read_tile_syntax_info(),
    including the av2_calculate_tile_cols/rows() side effects the parse depends on."""
    lvl, tier = sh["seq_max_level_idx"], 1 if sh["seq_tier"] else 0
    mib_log2 = {256: 6, 128: 5, 64: 4}[sh["sb_size"]]
    mi_rows = _align_pow2(sh["max_frame_height"], 3) >> 2
    mi_cols = _align_pow2(sh["max_frame_width"], 3) >> 2
    sb_cols = _align_pow2(mi_cols, mib_log2) >> mib_log2
    sb_rows = _align_pow2(mi_rows, mib_log2) >> mib_log2
    sb_size_log2 = mib_log2 + 2
    if lvl == SEQ_LEVEL_MAX:
        max_width_sb, max_area_sb = sb_cols, sb_cols * sb_rows
    else:
        max_width_sb = TILE_WIDTH_SCALE[tier][lvl] * MAX_TILE_WIDTH >> (sb_size_log2 + 2)
        max_area_sb = (TILE_AREA_SCALE[tier][lvl] * MAX_TILE_AREA) >> (2 * sb_size_log2 + 2)
    min_log2_cols = _tile_log2(max_width_sb, sb_cols)
    max_log2_cols = _tile_log2(1, min(sb_cols, MAX_TILE_COLS))
    max_log2_rows = _tile_log2(1, min(sb_rows, MAX_TILE_ROWS))
    min_log2 = max(_tile_log2(max_area_sb, sb_cols * sb_rows), min_log2_cols)
    t = dict(allow_tile_info_change=r.f(1), uniform_spacing=r.f(1))
    if t["uniform_spacing"]:
        log2_cols = min_log2_cols
        while log2_cols < max_log2_cols:
            if not r.bit():
                break
            log2_cols += 1
        # av2_calculate_tile_cols(), uniform: actual column count (scale_sb = 0)
        full = mi_cols >> mib_log2
        base = full >> log2_cols
        extra = full - (base << log2_cols)
        if base == 0:
            extra += sb_cols - full
        starts, start = [], 0
        while start < sb_cols and len(starts) < (1 << log2_cols):
            starts.append(start)
            start += base + (extra > 0)
            if extra > 0:
                extra -= 1
        cols = len(starts)
        col_start = starts + [sb_cols]
        log2_cols = _tile_log2(1, cols)
        min_log2_rows = max(min_log2 - log2_cols, 0)
        max_height_sb = sb_rows >> min_log2_rows
    else:
        width_sb, start, col_start = sb_cols, 0, []
        while width_sb > 0 and len(col_start) < MAX_TILE_COLS:
            size = 1 + r.quniform(min(width_sb, max_width_sb))
            col_start.append(start)
            start += size
            width_sb -= size
        cols = len(col_start)
        col_start.append(start + width_sb)
        log2_cols = _tile_log2(1, cols)
        widest = max([1] + [col_start[i + 1] - col_start[i] for i in range(cols)])
        area = sb_rows * sb_cols
        if min_log2:
            area >>= (min_log2 + 1)
        max_height_sb = max(area // widest, 1)
    if t["uniform_spacing"]:
        log2_rows = min_log2_rows
        while log2_rows < max_log2_rows:
            if not r.bit():
                break
            log2_rows += 1
        full = mi_rows >> mib_log2
        base = full >> log2_rows
        extra = full - (base << log2_rows)
        if base == 0:
            extra += sb_rows - full
        starts, start = [], 0
        while start < sb_rows and len(starts) < (1 << log2_rows):
            starts.append(start)
            start += base + (extra > 0)
            if extra > 0:
                extra -= 1
        rows = len(starts)
        row_start = starts + [sb_rows]
        t.update(log2_cols=log2_cols, log2_rows=_tile_log2(1, rows))
    else:
        height_sb, start, row_start = sb_rows, 0, []
        while height_sb > 0 and len(row_start) < MAX_TILE_ROWS:
            size = 1 + r.quniform(min(height_sb, max_height_sb))
            row_start.append(start)
            start += size
            height_sb -= size
        rows = len(row_start)
        row_start.append(start + height_sb)
    t.update(cols=cols, rows=rows, col_start_sb=col_start, row_start_sb=row_start)
    return t


def _read_sh_tail(r, sh, single, mono):
    """Rest of read_sequence_inter_group_tool_flags() after the DRL bits, the SCC,
    transform/quant/entropy, filter and tile groups, film_grain_params_present,
    the extension and the trailing bits (obu.c:694-718); zero padding after the
    trailing bits is accepted by the decoder (obu.c:3064-3071)."""
    sh["def_max_bvp_drl_bits"] = r.quniform(MAX_MAX_IBC_DRL_BITS - MIN_MAX_IBC_DRL_BITS + 1) + \
        MIN_MAX_IBC_DRL_BITS
    sh["allow_frame_max_bvp_drl_bits"] = r.f(1)
    sh["num_same_ref_compound"] = 0 if single else r.f(2)
    tip = 0 if single else r.f(1)
    sh["enable_tip"] = 1 + r.f(1) if tip else 0
    sh["enable_tip_hole_fill"] = r.f(1) if sh["enable_tip"] else 0
    sh["enable_mv_traj"] = 0 if single else r.f(1)
    sh["enable_bawp"] = r.f(1)
    sh["enable_cwp"] = 0 if single else r.f(1)
    sh["enable_imp_msk_bld"] = 0 if single else r.f(1)
    sh["enable_lf_sub_pu"] = 0 if single else r.f(1)
    sh["enable_tip_explicit_qp"] = r.f(1) if (sh["enable_tip"] == 1 and
                                              sh["enable_lf_sub_pu"]) else 0
    if single:
        sh["enable_opfl_refine"] = sh["enable_refinemv"] = 0
    else:
        sh["enable_opfl_refine"] = r.f(2)
        sh["enable_refinemv"] = r.f(1)
    sh["enable_tip_refinemv"] = r.f(1) if (sh["enable_tip"] and (
        sh["enable_opfl_refine"] or sh["enable_refinemv"])) else 0
    for k in ("enable_bru", "enable_adaptive_mvd", "enable_mvd_sign_derive", "enable_flex_mvres",
              "enable_global_motion", "enable_short_refresh_frame_flags"):
        sh[k] = 0 if single else r.f(1)
    sh["short_refresh_end_bit"] = r.pos
    # SCC group
    if single:
        sh["force_screen_content_tools"] = sh["force_integer_mv"] = 2
    else:
        sh["force_screen_content_tools"] = 2 if r.f(1) else r.f(1)
        if sh["force_screen_content_tools"] > 0:
            sh["force_integer_mv"] = 2 if r.f(1) else r.f(1)
        else:
            sh["force_integer_mv"] = 2
    # transform / quantization / entropy group
    sh["enable_fsc"] = r.f(1)
    sh["enable_idtx_intra"] = r.f(1) if not sh["enable_fsc"] else 1
    sh["enable_ist"] = r.f(1)
    sh["enable_inter_ist"] = r.f(1)
    sh["enable_chroma_dctonly"] = 0 if mono else r.f(1)
    sh["enable_inter_ddt"] = 0 if single else r.f(1)
    sh["reduced_tx_part_set"] = r.f(1)
    sh["enable_cctx"] = 0 if mono else r.f(1)
    tcq = r.f(1)
    if tcq and not single:
        tcq += r.f(1)
    sh["enable_tcq"] = tcq
    sh["enable_parity_hiding"] = r.f(1) if (tcq == 0 or tcq >= 2) else 0
    if single:
        sh["enable_avg_cdf"] = sh["avg_cdf_type"] = 1
    else:
        sh["enable_avg_cdf"] = r.f(1)
        sh["avg_cdf_type"] = r.f(1) if sh["enable_avg_cdf"] else 0
    sh["separate_uv_delta_q"] = 0 if mono else r.f(1)
    sh["equal_ac_dc_q"] = r.f(1)
    sh.update(base_y_dc_delta_q=0, y_dc_delta_q_enabled=0, base_uv_dc_delta_q=0,
              uv_dc_delta_q_enabled=0, base_uv_ac_delta_q=0, uv_ac_delta_q_enabled=0)
    if not sh["equal_ac_dc_q"]:
        sh["base_y_dc_delta_q"] = DELTA_DCQUANT_MIN + r.f(DELTA_DCQUANT_BITS)
        sh["y_dc_delta_q_enabled"] = r.f(1)
    if not mono:
        if not sh["equal_ac_dc_q"]:
            sh["base_uv_dc_delta_q"] = DELTA_DCQUANT_MIN + r.f(DELTA_DCQUANT_BITS)
            sh["uv_dc_delta_q_enabled"] = r.f(1)
        sh["base_uv_ac_delta_q"] = DELTA_DCQUANT_MIN + r.f(DELTA_DCQUANT_BITS)
        sh["uv_ac_delta_q_enabled"] = r.f(1)
        if sh["equal_ac_dc_q"]:
            sh["base_uv_dc_delta_q"] = sh["base_uv_ac_delta_q"]
    # filter group
    sh["disable_loopfilters_across_tiles"] = r.f(1)
    sh["enable_cdef"] = r.f(1)
    sh["enable_gdf"] = r.f(1)
    sh["gdf_unit_matches_sb_size"] = r.f(1) if (sh["enable_gdf"] and
                                                sh["sb_size"] not in (256, 128)) else 0
    sh["enable_restoration"] = r.f(1)
    m0 = m1 = 0
    if sh["enable_restoration"]:
        for i in range(1, RESTORE_SWITCHABLE_TYPES):
            m0 |= r.f(1) << i
        if r.f(1):
            m1 = DEF_UV_LR_TOOLS_DISABLE_MASK
            for i in range(1, RESTORE_SWITCHABLE_TYPES):
                if not DEF_UV_LR_TOOLS_DISABLE_MASK & (1 << i):
                    m1 |= r.f(1) << i
        else:
            m1 = m0 | DEF_UV_LR_TOOLS_DISABLE_MASK
    sh["lr_tools_disable_mask"] = [m0, m1]
    sh["enable_ccso"] = r.f(1)
    sh["ccso_unit_matches_sb_size"] = r.f(1) if sh["enable_ccso"] else 0
    if single:
        sh["enable_cdef_on_skip_txfm"] = "adaptive"
    elif r.f(1):
        sh["enable_cdef_on_skip_txfm"] = "always_on"
    else:
        sh["enable_cdef_on_skip_txfm"] = "disabled" if r.f(1) else "adaptive"
    sh["df_par_bits_minus2"] = r.f(2)
    # tile group
    sh["seq_tile_info_present_flag"] = r.f(1)
    if sh["seq_tile_info_present_flag"]:
        sh["tile_info"] = _read_sequence_tile_info(r, sh)
    sh["film_grain_params_present"] = r.f(1)
    bits_before_ext = r.pos
    sh["seq_extension_present_flag"] = r.f(1)
    if sh["seq_extension_present_flag"]:
        sh["extension_bits"] = obu_extension_bits(r.data, bits_before_ext, "sequence header")
        r.pos += sh["extension_bits"]
    ok, extra, extra_nz = r.trailing_bits()
    sh["trailing_ok"] = ok
    sh["extra_bytes"] = extra
    sh["extra_nonzero"] = extra_nz


# ----------------------------------------------------------------------------
# Layer configuration record (obu_lcr.c)
VIEW_TYPE_NAMES = {0: "unspecified", 1: "center", 2: "left", 3: "right", 4: "explicit"}
PURPOSE_NAMES = {0: "UNSPECIFIED_MULTIVIEW", 1: "STEREOSCOPIC_VIEWPORTS",
                 2: "IMMERSIVE_MULTIPLE_VIEWPORTS", 3: "IMMERSIVE_MULTIPLE_VIEWPORTS_ALPHA",
                 4: "IMMERSIVE_MULTIPLE_VIEWPORTS_DEPTH",
                 5: "IMMERSIVE_MULTIPLE_VIEWPORTS_ALPHA_DEPTH", 6: "MULTIVIEW_PLAYBACK",
                 7: "SUBREGION_PLAYBACK"}


def _read_ptl(r):  # read_lcr_seq_profile_tier_level_info
    return dict(lcr_seq_profile_idc=r.f(5), lcr_max_level_idx=r.f(5), lcr_tier_flag=r.f(1),
                lcr_max_mlayer_count=r.f(3), lcr_reserved_2bits=r.f(2))


def _read_xlayer_info(r, is_global, atlas_present):  # read_lcr_xlayer_info
    x = dict(lcr_rep_info_present_flag=r.f(1), lcr_xlayer_purpose_present_flag=r.f(1),
             lcr_xlayer_color_info_present_flag=r.f(1),
             lcr_embedded_layer_info_present_flag=r.f(1))
    if x["lcr_rep_info_present_flag"]:  # read_lcr_rep_info
        rep = dict(lcr_max_pic_width=r.uvlc(), lcr_max_pic_height=r.uvlc(),
                   lcr_format_info_present_flag=r.f(1), crop_window_present_flag=r.f(1))
        if rep["lcr_format_info_present_flag"]:
            rep["lcr_bit_depth_idc"] = r.uvlc()
            rep["lcr_chroma_format_idc"] = r.uvlc()
        if rep["crop_window_present_flag"]:
            rep["crop_win"] = [r.uvlc() for _ in range(4)]
        x["rep_info"] = rep
    if x["lcr_xlayer_purpose_present_flag"]:
        x["lcr_xlayer_purpose_id"] = r.f(7)
    if x["lcr_xlayer_color_info_present_flag"]:  # read_lcr_xlayer_color_info
        c = dict(layer_color_description_idc=r.rice_golomb(2))
        if c["layer_color_description_idc"] == 0:
            c["primaries_tc_mc"] = [r.f(8), r.f(8), r.f(8)]
        c["layer_full_range_flag"] = r.f(1)
        x["color_info"] = c
    x["align_bits_value"] = r.align_zero()
    if x["lcr_embedded_layer_info_present_flag"]:  # read_lcr_embedded_layer_info
        x["lcr_mlayer_map"] = r.f(8)
        layers = []
        for i in range(8):
            if not x["lcr_mlayer_map"] & (1 << i):
                continue
            L = dict(mlayer=i, lcr_tlayer_map=r.f(4))
            if atlas_present:
                L["lcr_layer_atlas_segment_id"] = r.f(8)
                L["lcr_priority_order"] = r.f(8)
                L["lcr_rendering_method"] = r.f(8)
            L["lcr_layer_type"] = r.f(8)
            if L["lcr_layer_type"] == 1:  # AUX_LAYER
                L["lcr_auxiliary_type"] = r.f(8)
            L["lcr_view_type"] = r.f(8)
            if L["lcr_view_type"] == 4:  # VIEW_EXPLICIT
                L["lcr_view_id"] = r.f(8)
            if i > 0:
                L["lcr_dependent_layer_map"] = r.f(i)
            L["lcr_same_sh_max_resolution_flag"] = r.f(1)
            if not L["lcr_same_sh_max_resolution_flag"]:
                L["lcr_max_expected_width"] = r.uvlc()
                L["lcr_max_expected_height"] = r.uvlc()
            L["align_bits_value"] = r.f((8 - r.pos % 8) % 8)
            layers.append(L)
        x["mlayers"] = layers
    elif is_global and atlas_present:
        x["lcr_xlayer_atlas"] = [r.f(8), r.f(8), r.f(8)]
    return x


def parse_lcr(payload, xlayer_id):
    """av2_read_layer_configuration_record_obu(). Returns a dict with all fields plus
    'trailing_ok', 'extra_bytes', 'consumed_exactly'. Raises BitstreamError."""
    r = BitReader(payload, "LCR")
    d = dict(kind="global" if xlayer_id == GLOBAL_XLAYER_ID else "local", xlayer_id=xlayer_id)
    if xlayer_id == GLOBAL_XLAYER_ID:  # read_lcr_global_info
        d["lcr_global_config_record_id"] = r.f(3)
        d["lcr_xlayer_map"] = r.f(31)
        xids = [i for i in range(31) if d["lcr_xlayer_map"] & (1 << i)]
        for k in ("lcr_aggregate_info_present_flag",
                  "lcr_seq_profile_tier_level_info_present_flag",
                  "lcr_global_payload_present_flag", "lcr_dependent_xlayers_flag",
                  "lcr_global_atlas_id_present_flag"):
            d[k] = r.f(1)
        d["lcr_global_purpose_id"] = r.f(7)
        d["lcr_doh_constraint_flag"] = r.f(1)
        d["lcr_enforce_tile_alignment_flag"] = r.f(1)
        d["lcr_global_atlas_id_or_reserved_3bits"] = r.f(3)
        d["lcr_reserved_zero_5bits"] = r.f(5)
        if d["lcr_aggregate_info_present_flag"]:
            d["aggregate"] = dict(lcr_config_idc=r.f(6), lcr_aggregate_level_idx=r.f(5),
                                  lcr_max_tier_flag=r.f(1), lcr_max_interop=r.f(4))
        if d["lcr_seq_profile_tier_level_info_present_flag"]:
            d["seq_ptl"] = [_read_ptl(r) for _ in xids]
        if d["lcr_global_payload_present_flag"]:
            d["payloads"] = []
            for n in xids:
                size = r.uleb()
                start = r.pos
                p = dict(xlayer=n, lcr_data_size=size)
                if d["lcr_dependent_xlayers_flag"] and n > 0:
                    p["lcr_num_dependent_xlayer_map"] = r.f(n)
                p["xlayer_info"] = _read_xlayer_info(r, True,
                                                     d["lcr_global_atlas_id_present_flag"])
                rem = size * 8 - (r.pos - start)
                for _ in range(max(rem, 0)):
                    r.bit()
                d["payloads"].append(p)
    else:  # read_lcr_local_info
        d["lcr_global_id"] = r.f(3)
        d["lcr_local_id"] = r.f(3)
        d["lcr_profile_tier_level_info_present_flag"] = r.f(1)
        d["lcr_local_atlas_id_present_flag"] = r.f(1)
        if d["lcr_profile_tier_level_info_present_flag"]:
            d["seq_ptl"] = _read_ptl(r)
        if d["lcr_local_atlas_id_present_flag"]:
            d["lcr_local_atlas_id"] = r.f(3)
        else:
            d["lcr_reserved_zero_3bits"] = r.f(3)
        d["lcr_reserved_zero_5bits"] = r.f(5)
        d["xlayer_info"] = _read_xlayer_info(r, False, d["lcr_local_atlas_id_present_flag"])
    bits_before_ext = r.pos
    d["lcr_extension_present_flag"] = r.f(1)
    if d["lcr_extension_present_flag"]:  # read_obu_extension_bits
        d["extension_bits"] = obu_extension_bits(payload, bits_before_ext, "LCR")
        r.pos += d["extension_bits"]
    ok, extra, extra_nz = r.trailing_bits()
    d["trailing_ok"] = ok
    d["extra_bytes"] = extra
    d["extra_nonzero"] = extra_nz
    d["consumed_exactly"] = ok and extra == 0
    return d


class BitWriter(object):
    def __init__(self):
        self.bits = []

    def f(self, v, n):
        for i in range(n - 1, -1, -1):
            self.bits.append((v >> i) & 1)

    def align(self):
        while len(self.bits) % 8:
            self.bits.append(0)

    def trailing(self):  # av2_add_trailing_bits
        self.bits.append(1)
        self.align()

    def bytes(self):
        assert len(self.bits) % 8 == 0
        return bytes(int("".join(map(str, self.bits[i:i + 8])), 2)
                     for i in range(0, len(self.bits), 8))


def default_view_types(n):
    return [4] * n, list(range(n))


def expected_purpose(n, view_types):
    """lcr_xlayer_purpose_id: 1 (STEREOSCOPIC_VIEWPORTS) for 2 views of types left,
    right, else 6 (MULTIVIEW_PLAYBACK)."""
    return 1 if (n == 2 and list(view_types) == [2, 3]) else 6


def write_local_lcr(n, profile, level, view_types=None, view_ids=None, purpose=None):
    """The local LCR SVT-AV2 writes, with the local branch of bitstream_lcr.c.
    Returns the complete OBU (obu_size + header + payload)."""
    if view_types is None:
        view_types, view_ids = default_view_types(n)
    if purpose is None:
        purpose = expected_purpose(n, view_types)
    w = BitWriter()
    w.f(0, 3)  # lcr_global_id
    w.f(1, 3)  # lcr_local_id
    ptl = 1 if n <= 7 else 0
    w.f(ptl, 1)
    w.f(0, 1)  # lcr_local_atlas_id_present_flag
    if ptl:
        w.f(profile, 5)
        w.f(level, 5)
        w.f(0, 1)  # tier
        w.f(n, 3)  # lcr_max_mlayer_count
        w.f(0, 2)  # reserved
    w.f(0, 3)
    w.f(0, 5)
    # xlayer info: rep 0, purpose 1, color 0, embedded 1
    w.f(0, 1)
    w.f(1, 1)
    w.f(0, 1)
    w.f(1, 1)
    w.f(purpose, 7)
    w.align()
    w.f((1 << n) - 1, 8)
    for i in range(n):
        w.f(1, 4)  # lcr_tlayer_map
        w.f(0, 8)  # lcr_layer_type TEXTURE
        w.f(view_types[i], 8)
        if view_types[i] == 4:
            w.f(view_ids[i], 8)
        if i > 0:
            w.f((1 << i) - 1, i)
        w.f(1, 1)  # lcr_same_sh_max_resolution_flag
        w.align()
    w.f(0, 1)  # lcr_extension_present_flag
    w.trailing()
    payload = w.bytes()
    hdr = write_obu_header(OBU_LAYER_CONFIGURATION_RECORD, 0, 0)
    return leb128_encode(len(hdr) + len(payload)) + hdr + payload


# Golden LCR OBUs (obu_size + header + payload) of 2 and 3 views with explicit view ids
# 0..N-1, as in test/MultiviewTest.cc
GOLDEN_LCR = {
    2: dict(profile=1, level=2, hex="11 40 06 08 88 00 50 c0 03 10 00 40 08 10 00 40 1c 40"),
    3: dict(profile=2, level=3,
            hex="15 40 06 10 cc 00 50 c0 07 10 00 40 08 10 00 40 1c 10 00 40 2e 40"),
}
# Golden OBU header bytes: (label, hex, type, tlayer, mlayer)
GOLDEN_HEADERS = [
    ("SH", "04", OBU_SEQUENCE_HEADER, 0, 0),
    ("LCR", "40", OBU_LAYER_CONFIGURATION_RECORD, 0, 0),
    ("CLK m0", "10", OBU_CLOSED_LOOP_KEY, 0, 0),
    ("TG m0", "1C", OBU_REGULAR_TILE_GROUP, 0, 0),
    ("TG m1", "9C 20", OBU_REGULAR_TILE_GROUP, 0, 1),
    ("TIP m1", "B8 20", OBU_REGULAR_TIP, 0, 1),
    ("TG m3", "9C 60", OBU_REGULAR_TILE_GROUP, 0, 3),
]
GOLDEN_TD = "01 08"  # svt_avm_encode_td: obu_size 1 + header 0x08 (xlayer 31 inferred)


def unhex(s):
    return bytes(int(t, 16) for t in s.split())


# ----------------------------------------------------------------------------
# Levels (av2/common/level.c av2_level_defs): name, max_picture_size, max_h, max_v,
# max_display_rate, max_decode_rate, max_header_rate
LEVELS = [
    ("2.0", 147456, 640, 640, 4423680, 5529600, 150),
    ("2.1", 278784, 880, 880, 8363520, 10454400, 150),
    ("3.0", 665856, 1360, 1360, 19975680, 24969600, 150),
    ("3.1", 1065024, 1720, 1720, 31950720, 39938400, 150),
    ("4.0", 2359296, 2560, 2560, 70778880, 77856768, 300),
    ("4.1", 2359296, 2560, 2560, 141557760, 155713536, 300),
    ("5.0", 8912896, 4975, 4975, 267386880, 273715200, 300),
    ("5.1", 8912896, 4975, 4975, 534773760, 547430400, 300),
    ("5.2", 8912896, 4975, 4975, 1069547520, 1094860800, 300),
    ("5.3", 8912896, 4975, 4975, 1069547520, 1176502272, 300),
    ("6.0", 35651584, 9951, 9951, 1069547520, 1176502272, 300),
    ("6.1", 35651584, 9951, 9951, 2139095040, 2189721600, 300),
    ("6.2", 35651584, 9951, 9951, 4278190080, 4379443200, 300),
    ("6.3", 35651584, 9951, 9951, 4278190080, 4706009088, 300),
    ("7.0", 142606336, 19902, 19902, 4278190080, 4706009088, 960),
    ("7.1", 142606336, 19902, 19902, 8556380160, 8758886400, 960),
    ("7.2", 142606336, 19902, 19902, 17112760320, 17517772800, 960),
    ("7.3", 142606336, 19902, 19902, 17112760320, 18824036352, 960),
    ("8.0", 530841600, 38400, 38400, 17112760320, 18824036352, 960),
    ("8.1", 530841600, 38400, 38400, 34225520640, 34910031052, 960),
    ("8.2", 530841600, 38400, 38400, 68451041280, 69820062105, 960),
    ("8.3", 530841600, 38400, 38400, 68451041280, 75296145408, 960),
]


def level_name(idx):
    if idx == SEQ_LEVEL_MAX:
        return "31(unconstrained)"
    return LEVELS[idx][0] if 0 <= idx < len(LEVELS) else "invalid(%d)" % idx


def level_index(name):
    """'3.1' -> 3; a bare major number means minor 0 ('3' -> 3.0); '31'/'max' -> 31."""
    s = str(name).strip()
    if s in ("31", "max"):
        return SEQ_LEVEL_MAX
    if s.isdigit() and len(s) == 1:
        s += ".0"
    for i, L in enumerate(LEVELS):
        if L[0] == s:
            return i
    raise ValueError("unknown level %r (use e.g. 3.0, 3.1, 5.0, or 31/max)" % name)


def level_max_ref_frames(idx, w, h, ref_frames, intrabc_reserve=True):
    """level.c av2_get_max_level_ref_frames() for one frame; intrabc_reserve applies the
    -1 the decoder applies to a frame with global IntraBC and filters on, except a CLK
    when max_mlayer_id == 0 (global IntraBC is only allowed on KEY / intra-only frames)."""
    if idx == SEQ_LEVEL_MAX or idx >= len(LEVELS):
        return 16
    cap = 16 if ref_frames != 8 else 8
    limit = LEVELS[idx][1] * 8 // (w * h)
    if intrabc_reserve:
        limit -= 1
    return min(cap, limit)


# SVT set_bitstream_level_tier() table: (w, h, fps, dim_mult) per index 0..20
_SVT_LEVEL_MATCH = [(512, 288, 30.0, 4), (704, 396, 30.0, 4), (1088, 612, 30.0, 4),
                    (1376, 774, 30.0, 4), (2048, 1152, 30.0, 3), (2048, 1152, 60.0, 3),
                    (4096, 2176, 30.0, 2), (4096, 2176, 60.0, 2), (4096, 2176, 120.0, 2),
                    None, (8192, 4352, 30.0, 2), (8192, 4352, 60.0, 2), (8192, 4352, 120.0, 2),
                    None, (16384, 8704, 30.0, 2), (16384, 8704, 60.0, 2),
                    (16384, 8704, 120.0, 2), None, (32768, 17408, 30.0, 2),
                    (32768, 17408, 60.0, 2), (32768, 17408, 120.0, 2)]


def svt_level_lower_bound(w, h, fps):
    for idx, m in enumerate(_SVT_LEVEL_MATCH):
        if m is None:
            continue
        lw, lh, lf, mult = m
        if (w * h <= lw * lh and w * h * fps <= lw * lh * lf and w <= lw * mult
                and h <= lh * mult):
            return idx
    return SEQ_LEVEL_MAX


MAX_TILE_SIZE_HEADER_RATE = 547430400  # Annex A: 3840x2160 * 60 fps * 1.1


def select_level(w, h, fps, n, ref_frames=16, sb_size=8):
    """The level of a multi-view stream, as svt_multiview_select_level() of multiview.c selects
    it: the lowest level, at or above the single-view level of the summed sample rate,
    that allows N views. Tier 0; every frame is one tile of the frame size rounded up to
    whole superblocks of sb_size (8: whole mode-info units, the SB size not known)."""
    lo = svt_level_lower_bound(w, h, fps * n)
    if lo == SEQ_LEVEL_MAX or w < 16 or h < 16:  # Annex A: frame width and height >= 16
        return SEQ_LEVEL_MAX
    tw, th = -(-w // sb_size) * sb_size, -(-h // sb_size) * sb_size
    for idx in range(lo, len(LEVELS)):
        _, mps, mh, mv, disp, dec, hdr = LEVELS[idx]
        if w * h > mps or w > mh or h > mv:
            continue
        if n * w * h * fps > disp or n * w * h * fps > dec:
            continue
        if n * fps > hdr:
            continue
        # Annex A tile limits: width, area, area x frame header rate (n * fps)
        if (tw > TILE_WIDTH_SCALE[0][idx] * MAX_TILE_WIDTH // 4
                or tw * th > TILE_AREA_SCALE[0][idx] * MAX_TILE_AREA // 4
                or tw * th * n * fps > TILE_AREA_SCALE[0][idx] * MAX_TILE_SIZE_HEADER_RATE / 4):
            continue
        if (8 * mps) // (w * h) - 1 < ref_frames:
            continue
        return idx
    return SEQ_LEVEL_MAX


def expected_level(w, h, fps, n, ref_frames=16, sb_size=8, intrabc_reserve=False):
    """The level of the sequence header: select_level(), with one view as well. With one view
    the encoder keeps the DPB slot of a global IntraBC frame only when intra-only frames can use
    global IntraBC (intrabc_reserve), which the sequence header does not tell."""
    if n == 1 and not intrabc_reserve:
        ref_frames -= 1
    return select_level(w, h, fps, n, ref_frames, sb_size)


# ----------------------------------------------------------------------------
# YUV helpers
def frame_bytes(w, h, bitdepth=8):
    return (w * h + 2 * ((w + 1) // 2) * ((h + 1) // 2)) * (2 if bitdepth > 8 else 1)


def plane_sizes(w, h):
    c = ((w + 1) // 2) * ((h + 1) // 2)
    return [w * h, c, c]


def yuv_frame_count(path, fsize):
    sz = os.path.getsize(path)
    return sz // fsize, sz % fsize


def iter_frames(path, fsize, start=0, count=None):
    with open(path, "rb") as f:
        f.seek(start * fsize)
        k = 0
        while count is None or k < count:
            b = f.read(fsize)
            if len(b) < fsize:
                return
            yield b
            k += 1


def sibling_stream(dec_path):
    """The stream a decode was made from, by the naming convention of the README:
    X.dec.yuv or X.dec_v<k>.yuv -> X.obu (None when the name does not follow it or
    X.obu does not exist)."""
    b = dec_path[:-4] if dec_path.endswith(".yuv") else dec_path
    k = b.rfind("_v")
    if k >= 0 and b[k + 2:].isdigit():
        b = b[:k]
    if not b.endswith(".dec"):
        return None
    p = b[:-4] + ".obu"
    return p if os.path.exists(p) else None


def import_numpy():
    """numpy lives in the user site-packages, which `python3 -I` hides; append it
    (after the stdlib paths) only when the plain import fails."""
    try:
        import numpy
    except ImportError:
        import site
        p = site.getusersitepackages()
        if p not in sys.path:
            sys.path.append(p)
        import numpy
    return numpy


def ranges(idx):
    """[1,2,3,7,9,10] -> '1-3,7,9-10'"""
    out, s = [], None
    idx = sorted(idx)
    for k, v in enumerate(idx):
        if s is None:
            s = p = v
        elif v == p + 1:
            p = v
        else:
            out.append("%d" % s if s == p else "%d-%d" % (s, p))
            s = p = v
        if k == len(idx) - 1:
            out.append("%d" % s if s == p else "%d-%d" % (s, p))
    return ",".join(out)
