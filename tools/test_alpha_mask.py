"""Execute the mask renderer with GE alpha/stencil semantics, not GL alpha writes."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parent.parent


class AlphaMaskTest(unittest.TestCase):
    def test_alpha_bytes_coverage_overlap_and_fallback(self):
        source = r'''
#include <assert.h>
#include <string.h>
#include <math.h>
#include "alpha_policy.h"
enum {GU_TRIANGLES,GU_TRIANGLE_STRIP,GU_TRIANGLE_FAN,GU_STENCIL_TEST,GU_ALPHA_TEST,
      GU_KEEP,GU_REPLACE,GU_NEVER,GU_ALWAYS,GU_LESS,GU_LEQUAL,GU_EQUAL,GU_GEQUAL,GU_GREATER,GU_NOTEQUAL,
      GU_SPRITES,GU_TEXTURE_2D,GU_LINEAR,GU_FALSE=0,GU_TRUE=1};
enum {GU_TEXTURE_32BITF=1,GU_COLOR_8888=2,GU_VERTEX_32BITF=4,GU_TRANSFORM_2D=8,
      RS_ZTEST=6,RS_ZWRITE=8};
typedef struct {float u,v;unsigned colour;float x,y,z;} GuVertex;
static int p4_2d_alpha_masks=1,rtt_target,render_state[64],enabled[16];
static unsigned sky_state[8],pixel_mask=0x00ffffff,bound_alpha_min,bound_alpha_max=255;
static unsigned mask=0x00ffffff,ref,afunc,aref,amask;
static unsigned framebuffer[256],calls,used;
static GuVertex memory[64];
static void sceGuEnable(int s){enabled[s]=1;}
static void sceGuDisable(int s){enabled[s]=0;}
static void sceGuStencilOp(int a,int b,int c){assert(a==GU_KEEP&&b==GU_KEEP&&c==GU_REPLACE);}
static void sceGuStencilFunc(int f,unsigned r,int m){assert(f==GU_ALWAYS&&m==255);ref=r;}
static void sceGuAlphaFunc(unsigned f,unsigned r,unsigned m){afunc=f;aref=r;amask=m;}
static void sceGuPixelMask(unsigned m){mask=m;}
static void sceGuDepthMask(int m){(void)m;}
static void *sceGuGetMemory(unsigned n){void *p=memory+used;used+=n/sizeof(GuVertex);assert(used<=64);return p;}
static void sceGuDrawArray(int prim,int type,int n,const void *ix,const void *pv){
    (void)prim;(void)type;assert(!ix&&n>=3);const GuVertex *v=pv;calls++;
    /* The second triangle covers only even pixels, with opposite alpha.
     * Fragment alpha is deliberately independent of stencil REPLACE. */
    for(unsigned x=0;x<256;x++){
        if(render_state[RS_ZTEST] && x>=192)continue; /* depth-failing fragments keep stencil */
        unsigned tri=(unsigned)v[0].x;
        if(tri && (x&1))continue;
        unsigned a=render_state[1] ? (tri?255-x:x) : v[0].colour>>24;
        if(enabled[GU_ALPHA_TEST]&&afunc==GU_EQUAL&&(a&amask)!=(aref&amask))continue;
        assert((mask&0xffffff)==0xffffff); /* RGB stays byte-identical. */
        /* Actual GE: alpha changes ONLY through stencil, not fragment output. */
        if(enabled[GU_STENCIL_TEST]){
            unsigned write=(~mask)>>24;
            unsigned old=framebuffer[x]>>24;
            framebuffer[x]=(framebuffer[x]&0xffffff)|(((old&~write)|(ref&write))<<24);
        }
    }
}
#include "mask_tiles.h"
#include "alpha_mask.h"
static int alpha_mask_tiles(const GuVertex *v,GuVertex **out,unsigned *low){(void)v;(void)out;(void)low;return -1;}
/* p4_mask_tiles: every screen pixel whose linear footprint has alpha lies in exactly one run, at the quad's own texel */
static void tiles(int wrap_edge,int tile){
    static unsigned char image[512*512],blocks[512*512];static unsigned pal[256];static GuVertex out[MASK_RUNS*2];static MaskCover c;
    static unsigned char hit[272][480];memset(hit,0,sizeof hit);memset(image,0,sizeof image);
    for(int i=1;i<256;i++)pal[i]=(unsigned)i<<24;pal[7]=0x00ffffff; /* entry 7: a colour without alpha */
    for(int y=0;y<512;y++)for(int x=0;x<512;x++)image[y*512+x]=(x>100&&x<140&&y>60&&y<90)||(x==300&&y==200)?200:(x&8?7:0);
    if(wrap_edge)for(int y=0;y<512;y++)image[y*512+511]=90;
    for(int y=0;y<512;y++)for(int x=0;x<512;x++)blocks[((y/8)*32+x/16)*128+(y%8)*16+x%16]=image[y*512+x];
    mask_cover_build(&c,blocks,32,64,pal);
    GuVertex v[4]={{.5f,.5f,~0u,0,0,9},{383.6f,.5f,~0u,481.5f,0,9},{.5f,310.7f,~0u,0,273.2f,9},{383.6f,310.7f,~0u,481.5f,273.2f,9}};
    int n=mask_tile_runs(&c,32,64,v,480,272,tile,out);assert(n>0&&n<=MASK_RUNS);
    for(int k=0;k<n;k++){const GuVertex *a=out+k*2,*b=a+1;
        for(int y=(int)a->y;y<(int)b->y;y++)for(int x=(int)a->x;x<(int)b->x;x++){hit[y][x]++;
            float u=a->u+(x+.5f-a->x)*(b->u-a->u)/(b->x-a->x),w=.5f+(x+.5f)*383.1f/481.5f;assert(fabsf(u-w)<.01f);}}
    int covered=0;
    for(int y=0;y<272;y++)for(int x=0;x<480;x++){
        int tu=(int)floorf(.5f+(x+.5f)*383.1f/481.5f-.5f),tv=(int)floorf(.5f+(y+.5f)*310.2f/273.2f-.5f),any=0;
        for(int j=0;j<2;j++)for(int i=0;i<2;i++)any|=pal[image[((tv+j)&511)*512+((tu+i)&511)]]>>24;
        assert(hit[y][x]<=1&&(!any||hit[y][x]));covered+=hit[y][x];}
    assert(covered<480*272/4);
    v[3].colour=0;assert(mask_tile_runs(&c,32,64,v,480,272,16,out)==-1);v[3].colour=~0u;
    v[1].u=v[3].u=600;assert(mask_tile_runs(&c,32,64,v,480,272,16,out)==-1);v[1].u=v[3].u=383.6f; /* past the image */
    v[1].x=v[3].x=400;assert(mask_tile_runs(&c,32,64,v,480,272,16,out)==-1);
}
int main(void){
    tiles(0,16);tiles(1,16);tiles(0,8);tiles(1,8);
    GuVertex v[6];memset(v,0,sizeof v);for(int i=0;i<6;i++)v[i].colour=0xffffffff;
    v[3].x=v[4].x=v[5].x=1;
    render_state[1]=1;sky_state[3]=0x717fb;
    for(unsigned x=0;x<256;x++)framebuffer[x]=0xa5123456;
    assert(draw_2d_alpha_mask(GU_TRIANGLES,6,v)&&calls==18);
    for(unsigned x=0;x<256;x++)assert(framebuffer[x]==(((x&1?x:255-x)<<24)|0x123456));
    assert(mask==pixel_mask&&!enabled[GU_ALPHA_TEST]);
    calls=0;render_state[RS_ZTEST]=1;sky_state[3]=0x31001; /* enemy appearance: NEVER + FB_ONLY */
    for(unsigned x=0;x<256;x++)framebuffer[x]=0xa5123456;
    assert(draw_2d_alpha_mask(GU_TRIANGLES,6,v)&&calls==18);
    for(unsigned x=0;x<256;x++)assert(framebuffer[x]==((x>=192?0xa5:(x&1?x:255-x))<<24|0x123456));
    render_state[RS_ZTEST]=0;sky_state[3]=0x717fb;
    calls=0;for(int i=0;i<6;i++)v[i].colour=0;
    assert(draw_2d_alpha_mask(GU_TRIANGLES,3,v)&&calls==1);
    for(int x=0;x<256;x++)assert(framebuffer[x]==0x123456); /* alpha zero really clears */
    render_state[1]=0;calls=0;for(int i=0;i<6;i++)v[i].colour=0x73000000;
    assert(draw_2d_alpha_mask(GU_TRIANGLES,3,v)&&calls==1);
    for(int x=0;x<256;x++)assert(framebuffer[x]==0x73123456);
    unsigned before=calls;
    sky_state[3]|=0x4000;assert(!draw_2d_alpha_mask(GU_TRIANGLES,3,v));sky_state[3]=0x735fb;
    assert(!draw_2d_alpha_mask(GU_TRIANGLES,3,v));sky_state[3]=0x717fb;
    rtt_target=1;assert(!draw_2d_alpha_mask(GU_TRIANGLES,3,v));rtt_target=0;
    p4_2d_alpha_masks=0;assert(!draw_2d_alpha_mask(GU_TRIANGLES,3,v));p4_2d_alpha_masks=1;
    assert(calls==before);
    render_state[RS_ZWRITE]=1;assert(draw_2d_alpha_mask(GU_TRIANGLES,3,v));render_state[RS_ZWRITE]=0;
    render_state[1]=1;for(int i=0;i<6;i++)v[i].colour=0xffffffff;
    calls=used=0;assert(draw_2d_alpha_mask(GU_TRIANGLE_STRIP,4,v)&&calls==18&&used==6);
    calls=used=0;assert(draw_2d_alpha_mask(GU_TRIANGLE_FAN,4,v)&&calls==18&&used==6);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix='p4-mask-test-') as name:
            folder = Path(name)
            c, exe = folder/'check.c', folder/'check.exe'
            c.write_text(source)
            cc = shutil.which('gcc') or shutil.which('clang')
            if cc:
                command = [cc, '-std=c11', '-O2', f'-I{ROOT / "port"}', str(c), '-o', str(exe)]
            else:
                vs = Path(os.environ.get('ProgramFiles', 'C:/Program Files'))/'Microsoft Visual Studio'
                compilers = sorted(vs.glob('*/Community/VC/Tools/MSVC/*/bin/Hostx64/x64/cl.exe'))
                kits = Path(os.environ.get('ProgramFiles(x86)', 'C:/Program Files (x86)'))/'Windows Kits/10'
                versions = sorted((kits/'Include').glob('10.*'))
                if not compilers or not versions:
                    self.skipTest('host C compiler unavailable')
                compiler, headers = compilers[-1], versions[-1]
                vc = compiler.parents[3]
                command = [str(compiler), '/nologo', '/std:c11', '/O2', f'/I{ROOT / "port"}',
                           f'/I{vc / "include"}', f'/I{headers / "ucrt"}', str(c),
                           f'/Fe:{exe}', f'/Fo:{folder / "check.obj"}', '/link',
                           f'/LIBPATH:{vc / "lib/x64"}',
                           f'/LIBPATH:{kits / "Lib" / headers.name / "ucrt/x64"}',
                           f'/LIBPATH:{kits / "Lib" / headers.name / "um/x64"}']
            result = subprocess.run(command, cwd=folder, capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout+result.stderr)
            result = subprocess.run([str(exe)], capture_output=True, text=True, timeout=10)
            self.assertEqual(result.returncode, 0, result.stdout+result.stderr)


if __name__ == '__main__':
    unittest.main()
