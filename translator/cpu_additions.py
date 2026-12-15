"""Architectural and SIMD additions retained on top of lift.py."""


def install(lift):
    def cmpxchg8b(self, ops, prefix):
        if len(ops) != 1 or ops[0].kind != "mem":
            raise lift.Unsupported("cmpxchg8b operand")
        ea = self.ea(ops[0])
        self.e("{ uint32_t a_=" + ea + ";uint64_t m_=ld64(a_),want_=((uint64_t)edx<<32)|eax;int same_=m_==want_;")
        self.e("int cf_=x86_cc(&F,CC_B),pf_=x86_cc(&F,CC_P),sf_=x86_cc(&F,CC_S),of_=x86_cc(&F,CC_O);")
        self.e("if(same_)st64(a_,((uint64_t)ecx<<32)|ebx);else{eax=(uint32_t)m_;edx=(uint32_t)(m_>>32);}")
        self.e("F.op=FL_EXPL;F.cf=cf_;F.pf=pf_;F.sf=sf_;F.of=of_;F.zf=same_; }")

    def pause(self, ops, prefix):
        self.e("oa_cpu_pause();")

    def psraw(self, ops, p):
        self._mmx_shift(ops, "oa_mmx_psraw")

    def pmullw(self, ops, p):
        self._mmx2(ops, "oa_mmx_pmullw")

    def _btx(self, ops, mode):
        o, b = ops
        bits = self.size(o)
        if bits not in (16, 32):
            raise lift.Unsupported(f"{mode} width {bits}")
        mask = bits - 1
        shift = 5 if bits == 32 else 4
        step = bits // 8
        op_expr = {"bts": "v | m", "btr": "v & ~m", "btc": "v ^ m"}[mode]
        if o.kind == "mem" and b.kind == "reg":
            self.e(
                f"{{ int32_t n = (int32_t){self.rd(b, 32)}; "
                f"uint32_t addr = {self.ea(o)} + (uint32_t)((n >> {shift}) * {step}); "
                f"uint32_t v = ld{bits}(addr); uint32_t bit = (uint32_t)(n & {mask}); "
                f"uint32_t m = 1u << bit; int cf = (int)((v >> bit) & 1u); "
                f"int z = x86_zf(&F), s = x86_sf(&F), pp = x86_pf(&F), of = x86_of(&F); "
                f"v = ({op_expr}) & {(1 << bits) - 1}u; st{bits}(addr, v); "
                f"F.op = FL_EXPL; F.cf = cf; F.zf = z; F.sf = s; F.pf = pp; F.of = of; }}"
            )
            return
        if o.kind == "mem":
            self.e(
                f"{{ uint32_t addr = {self.ea(o)}; uint32_t v = ld{bits}(addr); "
                f"uint32_t bit = {self.rd(b, 32)} & {mask}u; uint32_t m = 1u << bit; "
                f"int cf = (int)((v >> bit) & 1u); "
                f"int z = x86_zf(&F), s = x86_sf(&F), pp = x86_pf(&F), of = x86_of(&F); "
                f"v = ({op_expr}) & {(1 << bits) - 1}u; st{bits}(addr, v); "
                f"F.op = FL_EXPL; F.cf = cf; F.zf = z; F.sf = s; F.pf = pp; F.of = of; }}"
            )
            return
        self.e(
            f"{{ uint32_t v = {self.rd(o, bits)}; uint32_t bit = {self.rd(b, 32)} & {mask}u; "
            f"uint32_t m = 1u << bit; int cf = (int)((v >> bit) & 1u); "
            f"int z = x86_zf(&F), s = x86_sf(&F), pp = x86_pf(&F), of = x86_of(&F); "
            f"v = ({op_expr}) & {(1 << bits) - 1}u; {self.wr(o, bits, 'v')} "
            f"F.op = FL_EXPL; F.cf = cf; F.zf = z; F.sf = s; F.pf = pp; F.of = of; }}"
        )

    def bts(self, ops, p):
        _btx(self, ops, "bts")

    def btr(self, ops, p):
        _btx(self, ops, "btr")

    def btc(self, ops, p):
        _btx(self, ops, "btc")

    def maxsd(self, ops, p):
        d, s = ops
        self._need(d, "xmm")
        b = f"ctx->xmm[{s.idx}].d[0]" if s.kind == "xmm" else f"ldd({self.ea(s)})"
        self.e(f"{{ double a = ctx->xmm[{d.idx}].d[0], b = {b}; ctx->xmm[{d.idx}].d[0] = (a > b) ? a : b; }}")

    def minsd(self, ops, p):
        d, s = ops
        self._need(d, "xmm")
        b = f"ctx->xmm[{s.idx}].d[0]" if s.kind == "xmm" else f"ldd({self.ea(s)})"
        self.e(f"{{ double a = ctx->xmm[{d.idx}].d[0], b = {b}; ctx->xmm[{d.idx}].d[0] = (a < b) ? a : b; }}")

    def stc(self, ops, p):
        self.e("{ int z = x86_zf(&F), s = x86_sf(&F), pp = x86_pf(&F), of = x86_of(&F); "
               "F.op = FL_EXPL; F.cf = 1; F.zf = z; F.sf = s; F.pf = pp; F.of = of; }")

    lift.FnLifter.i_cmpxchg8b = cmpxchg8b
    lift.FnLifter.i_pause = pause
    lift.FnLifter.i_psraw = psraw
    lift.FnLifter.i_pmullw = pmullw
    lift.FnLifter.i_bts = bts
    lift.FnLifter.i_btr = btr
    lift.FnLifter.i_btc = btc
    lift.FnLifter.i_maxsd = maxsd
    lift.FnLifter.i_minsd = minsd
    lift.FnLifter.i_stc = stc
