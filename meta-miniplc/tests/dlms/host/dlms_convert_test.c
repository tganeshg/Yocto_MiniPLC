/* Limits of to_words() in dlms_master.c (no meter, no Gurux). */
#include "dlms_master.c"

int  dlc_config_load(const char *p, dlc_conn_t *c, dlc_read_t *r, int m, int *n)
{ (void)p; (void)c; (void)r; (void)m; *n = 0; return 0; }
int  dlc_dtype_words(dlc_dtype_t dt)
{ return dt <= DLC_DT_I16 ? 1 : (dt == DLC_DT_U32 || dt == DLC_DT_I32 || dt == DLC_DT_F32) ? 2 : 4; }
gxb_session *gxb_open(const char *a, uint16_t b, uint16_t c, uint32_t d, int e, const char *f, int g, int *h)
{ (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; (void)g; (void)h; return NULL; }
void gxb_close(gxb_session *s) { (void)s; }
int  gxb_read(gxb_session *s, int o, const char *n, int a, gxb_value_t *v)
{ (void)s; (void)o; (void)n; (void)a; (void)v; return 1; }
const char *gxb_strerror(int rc) { (void)rc; return ""; }

static int fails, n;
static void t(const char *what, dlc_dtype_t dt, gxb_value_t v, int reason, uint64_t want)
{
    dlc_read_t e = { .dtype = dt };
    uint16_t w[4] = { 0 };
    int r = (int)to_words(&e, &v, w);
    uint64_t got = 0;
    for (int i = 0; i < dlc_dtype_words(dt); i++) got |= (uint64_t)w[i] << (16 * i);
    int ok = r == reason && (reason || got == want);
    n++;
    if (!ok) { fails++; printf("  FAIL  %s: reason %d (want %d), 0x%llx (want 0x%llx)\n", what, r, reason,
                               (unsigned long long)got, (unsigned long long)want); }
}
#define U(x) (gxb_value_t){ .kind = GXB_V_UINT, .u = (x) }
#define I(x) (gxb_value_t){ .kind = GXB_V_INT, .i = (x) }
#define F(x) (gxb_value_t){ .kind = GXB_V_FLOAT, .f = (x) }
#define OOR MDCU_R_OUT_OF_RANGE
#define T(dt, v, why, want) t(#dt " <- " #v, DLC_DT_##dt, v, why, (uint64_t)(want))

int main(void)
{
    T(U16, U(65535), 0, 65535);          T(U16, U(65536), OOR, 0);       T(U16, I(-1), OOR, 0);
    T(U16, I(0), 0, 0);                  T(U16, F(65535.4), 0, 65535);   T(U16, F(65535.5), OOR, 0);
    T(U16, F(-0.4), 0, 0);               T(U16, F(-0.6), OOR, 0);
    T(I16, I(-32768), 0, 0x8000);        T(I16, I(-32769), OOR, 0);      T(I16, U(32767), 0, 32767);
    T(I16, U(32768), OOR, 0);            T(I16, F(-32768.4), 0, 0x8000); T(I16, I(-1), 0, 0xFFFF);
    T(U32, U(4294967295u), 0, 4294967295u); T(U32, U(4294967296ULL), OOR, 0);
    T(I32, I(-2147483648LL), 0, 0x80000000u); T(I32, I(-2147483649LL), OOR, 0);
    T(I32, U(2147483648u), OOR, 0);      T(I32, F(2147483647.4), 0, 2147483647);
    T(U64, U(UINT64_MAX), 0, UINT64_MAX); T(U64, I(-1), OOR, 0);         T(U64, F(18446744073709551616.0), OOR, 0);
    T(U64, F(9223372036854775808.0), 0, 1ULL << 63);
    T(I64, I(INT64_MIN), 0, 1ULL << 63); T(I64, I(INT64_MAX), 0, INT64_MAX);
    T(I64, U(1ULL << 63), OOR, 0);       T(I64, F(-9223372036854775808.0), 0, 1ULL << 63);
    T(I64, F(9223372036854775808.0), OOR, 0);
    T(U32, F(NAN), OOR, 0);              T(F32, F(NAN), OOR, 0);         T(F64, F(INFINITY), OOR, 0);
    T(F32, F(1e39), OOR, 0);             T(F32, F(-2.5), 0, 0xC0200000u); T(F32, U(3), 0, 0x40400000u);
    T(F64, I(-2), 0, 0xC000000000000000ULL); T(F64, F(1e39), 0, 0x48078287F49C4A1DULL);
    t("string", DLC_DT_U32, (gxb_value_t){ .kind = GXB_V_STR }, MDCU_R_BAD_TYPE, 0);
    t("nothing", DLC_DT_F32, (gxb_value_t){ .kind = GXB_V_NONE }, MDCU_R_BAD_TYPE, 0);
    printf("  %s  %d conversions\n", fails ? "FAIL" : "PASS", n);
    return fails != 0;
}
