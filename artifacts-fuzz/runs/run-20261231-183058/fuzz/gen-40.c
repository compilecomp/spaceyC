/* custom23 generated input; seed 0x7a91 */
/* section: static_asserts */
static_assert ( 1 ) ;
static_assert ( 'c' ) ;
static_assert ( 68 , "ok" ) ;
int vxhcge_1 ;
/* section: fnptr_array */
int ( * vxdce_2 [ 2 ] ) ( int ) ;
/* section: undef_redefine */
#define vxM3c 4
int vxdea_4 [ vxM3c ] ;
#undef vxM3c
#define vxM3c 17
int vx_5 [ vxM3c ] ;
/* section: paste_stringize */
#define vxM6a(a, b) a ## b
#define vxM7c(x) # x
int vxdcdf_8 ;
static_assert ( 1 , vxM7c ( value is ) ) ;
int vxM6a ( vx , 1 ) ;

