/*
 * CE-Net Cinema 3D | MIT
 * Single-render-thread software pipeline for a tightly packed Cairo ARGB32 plate.
 * Linux: cc -std=c11 -O3 -shared -fPIC ce_cinema_3d_raster.c -lm -o libce_cinema_3d_raster.so
 * World: +Y up, radians except vertical FOV and joint overrides (degrees).
 * Box sizes are full extents. Use one thread per process and world units
 * near the camera origin, with finite float32 values on the draw ABI.
 * Solid pass writes reciprocal camera depth. All emissive primitives are deferred
 * until end_frame, so even the first wire submitted sees the final occlusion map.
 */
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define NEAR_Z 0.075f
#define TAU 6.283185307179586f

typedef struct { float x, y, z; } Vec;
typedef struct { Vec x, y, z; } Basis;
typedef struct { float x, y, q; } Screen;
typedef struct {
    Screen a, b;
    uint32_t color;
    float alpha, radius;  /* positive: screen px, negative: world units */
} Stroke;

static struct {
    int w, h, error;
    uint32_t *pixels;
    float *depth;
    size_t capacity;
    Vec eye;
    Basis axes;
    float focal, ox, oy;
    Stroke *lines;
    size_t count, limit;
    float joint[8];
    int posed;
} frame;

static inline Vec v(float x, float y, float z) { return (Vec){x,y,z}; }
static inline Vec add(Vec a, Vec b) { return v(a.x+b.x,a.y+b.y,a.z+b.z); }
static inline Vec sub(Vec a, Vec b) { return v(a.x-b.x,a.y-b.y,a.z-b.z); }
static inline Vec mul(Vec a, float s) { return v(a.x*s,a.y*s,a.z*s); }
static inline float dot(Vec a, Vec b) { return a.x*b.x+a.y*b.y+a.z*b.z; }
static inline Vec cross(Vec a, Vec b) {
    return v(a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x);
}
static inline Vec unit(Vec a) {
    float d = dot(a,a);
    return d > 1.e-16f ? mul(a,1.f/sqrtf(d)) : v(0,0,0);
}
static inline Vec mix(Vec a, Vec b, float u) { return add(a,mul(sub(b,a),u)); }
static inline float lo(float a, float b) { return a < b ? a : b; }
static inline float hi(float a, float b) { return a > b ? a : b; }
static inline float sat(float a) { return lo(1,hi(0,a)); }
static inline float sq(float x) { return x*x; }
static inline Vec rgb(uint32_t c) { return v((c>>16)&255u,(c>>8)&255u,c&255u); }
static inline uint32_t pack(Vec c) {
    return 0xff000000u | ((uint32_t)hi(0,lo(c.x,255))<<16) |
           ((uint32_t)hi(0,lo(c.y,255))<<8) | (uint32_t)hi(0,lo(c.z,255));
}
static inline void light(uint32_t *pixel, Vec energy, float amount) {
    *pixel = pack(add(rgb(*pixel),mul(energy,amount)));
}

static Basis rotation(float x, float y, float z) {
    float a=cosf(x), b=sinf(x), c=cosf(y), d=sinf(y), e=cosf(z), f=sinf(z);
    return (Basis){v(c*e,c*f,-d),v(b*d*e-a*f,b*d*f+a*e,b*c),
                   v(a*d*e+b*f,a*d*f-b*e,a*c)};
}
static inline Vec rotate(Basis r, Vec p) {
    return add(add(mul(r.x,p.x),mul(r.y,p.y)),mul(r.z,p.z));
}
static inline Vec camera(Vec p) {
    Vec d=sub(p,frame.eye);
    return v(dot(d,frame.axes.x),dot(d,frame.axes.y),dot(d,frame.axes.z));
}
static inline Screen project(Vec p) {
    float q=1.f/p.z, k=frame.focal*q;
    return (Screen){frame.ox+p.x*k,frame.oy-p.y*k,q};
}
static Vec intersect_near(Vec a, Vec b) {
    Vec p=mix(a,b,(NEAR_Z-a.z)/(b.z-a.z));
    p.z=NEAR_Z;
    return p;
}

void r3d_begin_frame(uint32_t *argb, int w, int h, float fov_deg,
                     float cx, float cy, float cz, float tx, float ty, float tz, float roll) {
    frame.pixels=NULL;
    frame.error=1;
    frame.count=0;
    frame.posed=0;
    if (!argb || w<1 || h<1 || w>32768 || h>32768 ||
        !(fov_deg>1 && fov_deg<179)) return;
    size_t n=(size_t)w*h;
    if (n>frame.capacity) {
        if (n>SIZE_MAX/sizeof(*frame.depth)) return;
        float *p=realloc(frame.depth,n*sizeof(*p));
        if (!p) return;
        frame.depth=p;
        frame.capacity=n;
    }
    memset(frame.depth,0,n*sizeof(*frame.depth));
    frame.w=w;
    frame.h=h;
    frame.ox=0.5f*w;
    frame.oy=0.5f*h;
    frame.focal=frame.oy/tanf(fov_deg*(TAU/720.f));
    frame.eye=v(cx,cy,cz);
    Vec f=unit(sub(v(tx,ty,tz),frame.eye));
    if (!(dot(f,f)>=0.5f) || !isfinite(roll)) return;
    Vec r=unit(cross(f,fabsf(f.y)<0.999f ? v(0,1,0) : v(0,0,1)));
    Vec u=cross(r,f);
    float c=cosf(roll),s=sinf(roll);
    frame.axes=(Basis){add(mul(r,c),mul(u,s)),sub(mul(u,c),mul(r,s)),f};
    frame.pixels=argb;
    frame.error=0;
}

/* Optional off-axis projection keeps the subject square beside the type. */
void r3d_lens_shift(float dx, float dy) {
    frame.ox=frame.w*0.5f+dx;
    frame.oy=frame.h*0.5f+dy;
}
int r3d_status(void) { return frame.error; }
void r3d_shutdown(void) {
    free(frame.depth);
    free(frame.lines);
    memset(&frame,0,sizeof(frame));
}

static inline int finite_point(Screen p) {
    return isfinite(p.x) && isfinite(p.y) && isfinite(p.q);
}
typedef struct { Screen p; Vec color; } Vertex;

/* Half-open scanline spans at pixel centers. 1/z is affine in screen space.
 * Flat and Gouraud paths share coverage rules and depth. Vertex colors
 * are multiplied by reciprocal depth before interpolation. */
static inline void raster(Vertex va, Vertex vb, Vertex vc, uint32_t color, float alpha, int smooth) {
    Vertex tmp;
    if (vb.p.y<va.p.y) { tmp=va; va=vb; vb=tmp; }
    if (vc.p.y<va.p.y) { tmp=va; va=vc; vc=tmp; }
    if (vc.p.y<vb.p.y) { tmp=vb; vb=vc; vc=tmp; }
    Screen a=va.p, b=vb.p, c=vc.p;
    if (!finite_point(a) || !finite_point(b) || !finite_point(c)) return;
    float dy=c.y-a.y;
    if (dy<0.0001f || c.y<=0.5f || a.y>=frame.h) return;
    float slope=(c.x-a.x)/dy, dq=(c.q-a.q)/dy;
    float span=(b.x-a.x)-(b.y-a.y)*slope;
    if (fabsf(span)<0.0001f) return;
    float dx=((b.q-a.q)-(b.y-a.y)*dq)/span;
    int y0=(int)ceilf(hi(0,a.y-0.5f)), y1=(int)ceilf(lo(frame.h,c.y-0.5f));
    Vec ink=mul(rgb(color),alpha), dcol_x={0}, dcol_y={0};
    if (smooth) {
        dcol_y=mul(sub(vc.color,va.color),1.f/dy);
        dcol_x=mul(sub(sub(vb.color,va.color),mul(dcol_y,b.y-a.y)),1.f/span);
    }
    for (int y=y0; y<y1; y++) {
        float py=y+0.5f;
        Screen from=py<b.y ? a : b, to=py<b.y ? b : c;
        float x=a.x+(py-a.y)*slope;
        float other=from.x+(to.x-from.x)*((py-from.y)/(to.y-from.y));
        float left=hi(0,lo(x,other)-0.5f), right=lo(frame.w,hi(x,other)-0.5f);
        if (!(left<right)) continue;
        int x0=(int)ceilf(left), x1=(int)ceilf(right);
        float q0=a.q+(py-a.y)*dq+(x0+0.5f-x)*dx;
        size_t row=(size_t)y*frame.w;
        if (smooth) {
            Vec start=add(va.color,add(mul(dcol_y,py-a.y),mul(dcol_x,x0+0.5f-x)));
            for (int i=x0;i<x1;i++) {
                size_t k=row+i;
                float q=q0+(i-x0)*dx;
                if (!(q>frame.depth[k])) continue;
                frame.depth[k]=q;
                Vec src=mul(add(start,mul(dcol_x,i-x0)),alpha/q);
                frame.pixels[k]=pack(alpha>=1.f ? src : add(src,mul(rgb(frame.pixels[k]),1.f-alpha)));
            }
            continue;
        }
        for (int i=x0; i<x1; i++) {
            size_t k=row+i;
            float q=q0+(i-x0)*dx;
            if (q<=frame.depth[k]) continue;
            frame.depth[k]=q;
            frame.pixels[k]=alpha>=1.f ? color :
                pack(add(ink,mul(rgb(frame.pixels[k]),1.f-alpha)));
        }
    }
}

static inline void triangle(Screen a, Screen b, Screen c, uint32_t color, float alpha) {
    raster((Vertex){a,{0}},(Vertex){b,{0}},(Vertex){c,{0}},color,alpha,0);
}

static void face(Vec a, Vec b, Vec c, uint32_t color, float alpha) {
    if (a.z>=NEAR_Z && b.z>=NEAR_Z && c.z>=NEAR_Z) {
        triangle(project(a),project(b),project(c),color,alpha);
        return;
    }
    Vec in[3]={a,b,c}, prev=c;
    Screen out[4];
    int n=0;
    for (int k=0;k<3;k++) {
        Vec p=in[k];
        if ((p.z<NEAR_Z)!=(prev.z<NEAR_Z)) out[n++]=project(intersect_near(prev,p));
        if (p.z>=NEAR_Z) out[n++]=project(p);
        prev=p;
    }
    for (int i=2;i<n;i++) triangle(out[0],out[i-1],out[i],color,alpha);
}

static uint32_t shade(Vec normal, Vec view, uint32_t base, uint32_t neon) {
    const Vec key={-0.40825f,0.81650f,0.40825f};
    float diffuse=hi(0,dot(key,normal));
    float spec=sat(dot(normal,unit(add(view,key))));
    float rim=1.f-sat(dot(normal,view));
    Vec kicker=unit(add(view,v(0.9f,0.25f,-0.36f)));
    float strip=sq(sq(sq(sat(dot(normal,kicker)))));
    Vec metal=mul(rgb(base),0.38f+1.24f*diffuse);
    Vec edge=mul(rgb(neon),0.045f+0.39f*sq(rim)+0.21f*strip);
    Vec reflection=mul(v(185,221,255),0.55f*sq(sq(sq(sq(sq(spec)))))+0.055f*diffuse);
    return pack(add(metal,add(edge,reflection)));
}

static void queue(Vec a, Vec b, uint32_t color, float alpha, float radius) {
    if (!frame.pixels || alpha<=0 || (a.z<NEAR_Z && b.z<NEAR_Z)) return;
    if (a.z<NEAR_Z) a=intersect_near(a,b);
    if (b.z<NEAR_Z) b=intersect_near(b,a);
    Screen p=project(a), q=project(b);
    if (!finite_point(p) || !finite_point(q)) return;
    if (hi(p.x,q.x)<-24 || lo(p.x,q.x)>frame.w+24 ||
        hi(p.y,q.y)<-24 || lo(p.y,q.y)>frame.h+24) return;
    if (frame.count==frame.limit) {
        if (frame.limit>SIZE_MAX/(2*sizeof(Stroke))) { frame.error=2; return; }
        size_t cap=frame.limit ? frame.limit*2 : 4096;
        Stroke *lines=realloc(frame.lines,cap*sizeof(*lines));
        if (!lines) { frame.error=2; return; }
        frame.lines=lines;
        frame.limit=cap;
    }
    frame.lines[frame.count++]=(Stroke){p,q,color,alpha,radius};
}

/* Fuzzy subpixel points, including the moving hot spot of a laser. */
static void point(Screen p, Vec color, float r) {
    if (p.x < -r || p.y < -r || p.x >= frame.w+r || p.y >= frame.h+r) return;
    float inv=1.f/(r*r);
    int x0=(int)hi(0,p.x-r), x1=(int)lo(frame.w,p.x+r+1);
    int y0=(int)hi(0,p.y-r), y1=(int)lo(frame.h,p.y+r+1);
    for (int y=y0;y<y1;y++) {
        float dy=sq(y+0.5f-p.y);
        for (int x=x0;x<x1;x++) {
            float fall=1.f-(sq(x+0.5f-p.x)+dy)*inv;
            size_t i=(size_t)y*frame.w+x;
            if (fall>0 && frame.depth[i]<=p.q*1.003f)
                light(frame.pixels+i,color,sq(sq(fall)));
        }
    }
}

/* Walk the dominant axis, clipping before iteration even across the near plane.
 * Lasers have perspective-varying cross sections. The tube wall offsets center
 * depth toward the eye; an additive skirt supplies the outer glow. */
static void stroke(const Stroke *line) {
    Screen a=line->a,b=line->b;
    Vec color=mul(rgb(line->color),line->alpha);
    float radius=line->radius;
    int vertical=fabsf(b.y-a.y)>fabsf(b.x-a.x);
    if (vertical) {
        a=(Screen){a.y,a.x,a.q};
        b=(Screen){b.y,b.x,b.q};
    }
    if (a.x>b.x) { Screen tmp=a; a=b; b=tmp; }
    int w=vertical ? frame.h : frame.w, h=vertical ? frame.w : frame.h;
    int first=(int)ceilf(hi(0,lo(w,a.x-0.5f)));
    int last=(int)ceilf(hi(0,lo(w,b.x-0.5f)));
    if (last<=first) {
        if (a.x>=0 && a.x<w && b.x-a.x<1.f)
            point(line->a,color,radius<0 ? 2.2f : radius);
        return;
    }
    float inv=1.f/(b.x-a.x), slope=(b.y-a.y)*inv, dz=(b.q-a.q)*inv;
    float cos_a=1.f/sqrtf(1.f+sq(slope));
    for (int x=first;x<last;x++) {
        float delta=x+0.5f-a.x;
        float y=a.y+delta*slope, q=a.q+delta*dz;
        float r=radius<0 ? lo(4.5f,hi(0.8f,-radius*frame.focal*q)) : radius;
        float skirt=r*2.7f+0.5f, ext=skirt/cos_a;
        if (!(y>=-ext && y<h+ext)) continue;
        int j0=(int)hi(0,y-ext), j1=(int)lo(h,y+ext+1);
        float reach=q*1.003f;
        float inv_r=1.f/r;
        float tube_depth=radius<0 ? q*r/frame.focal : 0.f;
        float inv_skirt=1.f/skirt;
        for (int j=j0;j<j1;j++) {
            size_t k=vertical ? (size_t)x*frame.w+j : (size_t)j*frame.w+x;
            float d=fabsf(j+0.5f-y)*cos_a;
            /* Circular tube profile, from the front wall back to the limb. */
            float wall=tube_depth>0 && d<r ? sqrtf(1.f-sq(d*inv_r)) : 0.f;
            if (frame.depth[k]>reach+tube_depth*wall) continue;
            float core=sat(r+0.5f-d);
            float glow=hi(0,1.f-d*inv_skirt);
            light(frame.pixels+k,color,0.80f*core+0.43f*sq(glow)+0.26f*sq(wall));
        }
    }
}

void r3d_end_frame(void) {
    if (!frame.pixels) return;
    for (size_t i=0;i<frame.count;i++) stroke(frame.lines+i);
    frame.pixels=NULL;
    frame.count=0;
}

/* Convex solids share shading and edge selection. Each front edge is emitted
 * once. Triangulation diagonals on a planar quad are never outlined. */
static void solid(Vec center, Basis rot, const Vec *points, int n,
                  const uint8_t *indices, int sides, int faces,
                  uint32_t fill, uint32_t wire, float opacity, float strength) {
    if (!frame.pixels) return;
    Vec world[12], view[12];
    unsigned int used[12]={0};
    for (int i=0;i<n;i++) {
        world[i]=add(center,rotate(rot,points[i]));
        view[i]=camera(world[i]);
    }
    for (int i=0;i<faces;i++) {
        const uint8_t *f=indices+sides*i;
        Vec a=world[f[0]], b=world[f[1]], c=world[f[2]];
        Vec normal=unit(cross(sub(b,a),sub(c,a)));
        if (dot(normal,sub(a,center))<0) normal=mul(normal,-1);
        Vec middle=sides==4 ? mix(a,c,0.5f) : mul(add(add(a,b),c),1.f/3.f);
        Vec eye=sub(frame.eye,middle);
        if (dot(normal,eye)<=0 && opacity>0) continue;
        if (opacity>0) {
            uint32_t col=shade(normal,unit(eye),fill,wire);
            face(view[f[0]],view[f[1]],view[f[2]],col,sat(opacity));
            if (sides==4) face(view[f[0]],view[f[2]],view[f[3]],col,sat(opacity));
        }
        if (strength<=0) continue;
        for (int e=0;e<sides;e++) {
            int p=f[e], q=f[(e+1)%sides];
            if (used[p] & (1u<<q)) continue;
            used[p]|=1u<<q;
            used[q]|=1u<<p;
            queue(view[p],view[q],wire,strength,0.84f);
        }
    }
}

void r3d_draw_box(float x, float y, float z, float sx, float sy, float sz,
                  float rx, float ry, float rz, uint32_t fill_rgb, uint32_t wire_rgb,
                  float fill_a, float wire_a) {
    static const uint8_t quads[]={
        0,1,3,2, 4,5,7,6, 0,1,5,4, 2,3,7,6, 0,2,6,4, 1,3,7,5
    };
    Vec p[8];
    for (int i=0;i<8;i++) p[i]=v((i&1 ? .5f : -.5f)*sx,(i&2 ? .5f : -.5f)*sy,
                                 (i&4 ? .5f : -.5f)*sz);
    solid(v(x,y,z),rotation(rx,ry,rz),p,8,quads,4,6,fill_rgb,wire_rgb,fill_a,wire_a);
}

void r3d_draw_icosahedron(float x, float y, float z, float radius,
                          float rx, float ry, float rz, uint32_t fill_rgb, uint32_t wire_rgb,
                          float fill_a, float wire_a) {
    static const uint8_t tris[]={
        0,11,5, 0,5,1, 0,1,7, 0,7,10, 0,10,11,
        1,5,9, 5,11,4, 11,10,2, 10,7,6, 7,1,8,
        3,9,4, 3,4,2, 3,2,6, 3,6,8, 3,8,9,
        4,9,5, 2,4,11, 6,2,10, 8,6,7, 9,8,1
    };
    float a=0.5257311121f*radius, b=0.8506508084f*radius;
    const Vec pts[12]={{-a,b,0},{a,b,0},{-a,-b,0},{a,-b,0},
                       {0,-a,b},{0,a,b},{0,-a,-b},{0,a,-b},
                       {b,0,-a},{b,0,a},{-b,0,-a},{-b,0,a}};
    solid(v(x,y,z),rotation(rx,ry,rz),pts,12,tris,3,20,fill_rgb,wire_rgb,fill_a,wire_a);
}

void r3d_draw_ring(float x, float y, float z, float radius, int segs,
                   float rx, float ry, float rz, uint32_t wire_rgb, float alpha) {
    if (segs<3 || segs>65536 || radius<=0 || alpha<=0) return;
    Vec center=v(x,y,z);
    Basis r=rotation(rx,ry,rz);
    Vec prev=camera(add(center,mul(r.x,radius)));
    float step=TAU/segs;
    for (int i=1;i<=segs;i++) {
        float a=i*step;
        Vec next=camera(add(center,add(mul(r.x,radius*cosf(a)),mul(r.y,radius*sinf(a)))));
        queue(prev,next,wire_rgb,alpha,0.82f);
        prev=next;
    }
}

void r3d_draw_beam(float x1, float y1, float z1, float x2, float y2, float z2,
                   uint32_t color, float alpha, float pulse_t) {
    if (alpha<=0) return;
    Vec a=camera(v(x1,y1,z1)), b=camera(v(x2,y2,z2));
    queue(a,b,color,alpha*0.68f,-0.014f);
    if (pulse_t<0) return;  /* Solid guide, no packet. */
    float u=pulse_t-floorf(pulse_t);
    Vec p=mix(a,b,u);
    queue(mix(a,b,hi(0,u-0.18f)),p,color,alpha*0.78f,-0.022f);
    queue(mix(a,b,hi(0,u-0.052f)),p,0xeaffff,alpha,-0.015f);
    queue(p,p,color,alpha*1.35f,6.f);
    queue(p,p,0xffffff,alpha,2.7f);
}

void r3d_draw_grid(float y_plane, float spacing, int half_n, uint32_t color, float alpha) {
    if (half_n<1 || half_n>4096 || spacing<=0) return;
    float side=spacing*half_n;
    for (int i=-half_n;i<=half_n;i++) {
        float d=i*spacing;
        float power=alpha*(i%4 ? 0.45f : 1.f)*(1.f-0.78f*sq(d/side));
        queue(camera(v(d,y_plane,-side)),camera(v(d,y_plane,side)),color,power,0.58f);
        queue(camera(v(-side,y_plane,d)),camera(v(side,y_plane,d)),color,power,0.58f);
    }
}

static float random_unit(uint32_t *state) {
    *state^=*state<<13;
    *state^=*state>>17;
    *state^=*state<<5;
    return (float)(*state>>8)*(1.f/16777216.f);
}
void r3d_draw_particles(float t, int count, uint32_t color, float spread, float speed) {
    uint32_t seed=0x9e3779b9u;
    if (!frame.pixels || spread<=0 || count>1000000) return;
    for (int i=0;i<count;i++) {
        float x=random_unit(&seed)-0.5f;
        float y=random_unit(&seed)-0.5f;
        float velocity=speed*(0.4f+random_unit(&seed));
        float z=random_unit(&seed)+t*velocity/spread;
        z-=floorf(z);
        Vec p=camera(v(x*spread,y*spread,(z-0.5f)*spread));
        if (p.z<NEAR_Z) continue;
        float lum=(0.38f+0.38f*sq(sinf(t*2.7f+i)))*sat(12.f*lo(z,1.f-z));
        float size=lo(4.5f,1.5f+0.007f*frame.focal/p.z);
        queue(p,p,color,lum,size);
        if (i%7==0 || fabsf(speed)>5.f) {
            Vec tail=sub(p,mul(v(frame.axes.x.z,frame.axes.y.z,frame.axes.z.z),velocity*0.031f));
            queue(tail,p,color,lum*0.55f,0.48f);
        }
    }
}

/* Surfaces of revolution. A meridian stores axial position, radial extent,
 * unit normal in the same coordinates, and the strength of its parallel. */
typedef struct { float h,r,ny,nr,wire; } Profile;
typedef struct { Vec p, color; float facing; } Sample;

static inline Vertex projected(Sample s) {
    Screen p=project(s.p);
    return (Vertex){p,mul(s.color,p.q)};
}

static void smooth_face(Sample a, Sample b, Sample c, float alpha) {
    if (a.p.z>=NEAR_Z && b.p.z>=NEAR_Z && c.p.z>=NEAR_Z) {
        raster(projected(a),projected(b),projected(c),0,alpha,1);
        return;
    }
    Sample input[3]={a,b,c}, prev=c;
    Vertex out[4];
    int n=0;
    for (int i=0;i<3;i++) {
        Sample s=input[i];
        if ((s.p.z>=NEAR_Z)!=(prev.p.z>=NEAR_Z)) {
            float u=(NEAR_Z-prev.p.z)/(s.p.z-prev.p.z);
            Sample cut={intersect_near(prev.p,s.p),mix(prev.color,s.color,u),0};
            out[n++]=projected(cut);
        }
        if (s.p.z>=NEAR_Z) out[n++]=projected(s);
        prev=s;
    }
    for (int i=2;i<n;i++) raster(out[0],out[i-1],out[i],0,alpha,1);
}

static Basis along_y(Vec axis) {
    Vec x=unit(cross(axis,fabsf(axis.z)<.95f ? v(0,0,1) : v(1,0,0)));
    return (Basis){x,axis,cross(x,axis)};
}

/* Sweep a single pair of columns at a time. No per-object heap traffic.
 * End caps have separate normals to preserve the sharp machined shoulders. */
static void lathe(Vec origin, Basis basis, const Profile *profile, int rows,
                  int segments, int meridian_every, int caps,
                  uint32_t fill, uint32_t wire, float opacity, float strength) {
    Sample columns[2][49];
    Vec cap[2]={{0}};
    uint32_t cap_rgb[2]={0};
    if (caps && opacity>0) {
        for (int i=0;i<2;i++) {
            Vec n=mul(basis.y,i ? 1.f : -1.f);
            Vec center=add(origin,mul(basis.y,profile[i ? rows-1 : 0].h));
            Vec view=sub(frame.eye,center);
            cap[i]=camera(center);
            if (dot(view,n)>0) cap_rgb[i]=shade(n,unit(view),fill,wire);
        }
    }
    for (int col=0;col<=segments;col++) {
        float a=(col==segments ? 0 : col)*(TAU/segments);
        Vec radial=add(mul(basis.x,cosf(a)),mul(basis.z,sinf(a)));
        Sample *curr=columns[col&1], *prev=columns[1-(col&1)];
        for (int j=0;j<rows;j++) {
            Profile q=profile[j];
            Vec p=add(origin,add(mul(radial,q.r),mul(basis.y,q.h)));
            Vec n=add(mul(radial,q.nr),mul(basis.y,q.ny));
            Vec view=sub(frame.eye,p);
            curr[j]=(Sample){camera(p),rgb(shade(n,unit(view),fill,wire)),dot(view,n)};
            if (!col) continue;
            if (q.wire>0 && q.r>0)
                queue(prev[j].p,curr[j].p,wire,strength*q.wire,.8f);
            if (!j) continue;
            Sample x=prev[j-1], y=prev[j], z=curr[j], w=curr[j-1];
            if (opacity>0 && (x.facing>0 || y.facing>0 || z.facing>0 || w.facing>0)) {
                if (q.r>0) smooth_face(x,y,z,opacity);
                if (profile[j-1].r>0) smooth_face(x,z,w,opacity);
            }
            if (meridian_every>0 && col%meridian_every==0)
                queue(w.p,z.p,wire,.52f*strength,.65f);
        }
        if (col && caps) {
            for (int i=0;i<2;i++) {
                int j=i ? rows-1 : 0;
                if (cap_rgb[i] && profile[j].r>0)
                    face(cap[i],prev[j].p,curr[j].p,cap_rgb[i],opacity);
            }
        }
    }
}

void r3d_draw_cylinder(float x, float y, float z, float r_bot, float r_top,
                       float height, int segs, float rx, float ry, float rz,
                       uint32_t fill_rgb, uint32_t wire_rgb, float fill_a, float wire_a) {
    if (!frame.pixels || !(height>0 && r_bot>=0 && r_top>=0 && r_bot+r_top>0)
        || segs<3 || segs>4096) return;
    float dr=r_bot-r_top, length=hypotf(height,dr);
    Profile p[]={{-.5f*height,r_bot,dr/length,height/length,1},
                 { .5f*height,r_top,dr/length,height/length,1}};
    lathe(v(x,y,z),rotation(rx,ry,rz),p,2,segs,(segs+11)/12,1,
          fill_rgb,wire_rgb,sat(fill_a),sat(wire_a));
}

/* Endpoints are joint centers. A coincident pair becomes one ball. */
static void capsule(Vec a, Vec b, float r, uint32_t fill, uint32_t wire,
                    float opacity, float strength) {
    if (!frame.pixels || !(r>0)) return;
    Vec dir=sub(b,a);
    float length=sqrtf(dot(dir,dir));
    Basis axes=along_y(length>1.e-7f ? mul(dir,1.f/length) : v(0,1,0));
    float size=frame.focal*r/hi(NEAR_Z,lo(camera(a).z,camera(b).z));
    int steps=size<15 ? 2 : size<44 ? 4 : 7;
    int n=0;
    Profile p[16];
    for (int i=-steps;i<=steps;i++) {
        float phi=i*(TAU*.25f/steps), ny=sinf(phi), nr=abs(i)==steps ? 0 : cosf(phi);
        p[n++]=(Profile){(i>0 ? length : 0)+ny*r,nr*r,ny,nr,i==0 ? .9f : 0};
        if (i==0 && length>0) p[n++]=(Profile){length,r,0,1,.9f};
    }
    lathe(a,axes,p,n,steps*4,steps,0,fill,wire,sat(opacity),sat(strength));
}

void r3d_draw_capsule(float x1, float y1, float z1, float x2, float y2, float z2,
                      float radius, uint32_t fill_rgb, uint32_t wire_rgb,
                      float fill_a, float wire_a) {
    capsule(v(x1,y1,z1),v(x2,y2,z2),radius,fill_rgb,wire_rgb,fill_a,wire_a);
}

/* Orthogonal circle with arbitrary world-space normal. */
static void hoop(Vec center, Vec u, Vec w, float radius, int segs,
                 uint32_t color, float power, float width) {
    if (!(power>0)) return;
    Vec first=camera(add(center,mul(u,radius))), prev=first;
    for (int i=1;i<=segs;i++) {
        float a=i*(TAU/segs);
        Vec next=i==segs ? first :
            camera(add(center,add(mul(u,radius*cosf(a)),mul(w,radius*sinf(a)))));
        queue(prev,next,color,power,width);
        prev=next;
    }
}

void r3d_draw_planet_tilted(float x, float y, float z, float radius, float rot_y,
                            float tilt_z, uint32_t base_rgb, uint32_t wire_rgb, uint32_t atmo_rgb) {
    if (!frame.pixels || !(radius>0)) return;
    Vec center=v(x,y,z), delta=sub(frame.eye,center);
    float dist=sqrtf(dot(delta,delta));
    if (!(dist>radius)) return;
    Profile p[49];
    for (int j=0;j<=48;j++) {
        float a=(j-24)*(TAU/96), ny=sinf(a), nr=j==0 || j==48 ? 0 : cosf(a);
        float wire=j==24 ? 1 : j%4==0 ? .5f : 0;
        p[j]=(Profile){radius*ny,radius*nr,ny,nr,wire};
    }
    lathe(center,rotation(0,rot_y,tilt_z),p,49,96,6,0,base_rgb,wire_rgb,1,.65f);
    /* Tangency plane is displaced toward the camera by r^2/d even off-axis. */
    Basis sky=along_y(mul(delta,1.f/dist));
    float k=radius/dist;
    Vec limb=add(center,mul(sky.y,radius*k));
    float r=radius*sqrtf(hi(0,1-k*k));
    hoop(limb,sky.x,sky.z,r,128,atmo_rgb,.16f,7.f);
    hoop(limb,sky.x,sky.z,r,128,atmo_rgb,.91f,1.35f);
}

void r3d_draw_planet(float x, float y, float z, float radius, float rot_y,
                     uint32_t base_rgb, uint32_t wire_rgb, uint32_t atmo_rgb) {
    r3d_draw_planet_tilted(x,y,z,radius,rot_y,0,base_rgb,wire_rgb,atmo_rgb);
}

typedef struct { float angle,r; } Polar;
typedef struct { Vec outer[2], inner[2], offset; } GearSlice;

static inline void plate(Vec a, Vec b, Vec c, Vec d, uint32_t color, float alpha) {
    face(a,b,c,color,alpha);
    face(a,c,d,color,alpha);
}

/* Standard full-depth, unshifted 20 degree spur tooth with radial clearance
 * below the base circle. The involute parameter t=tan(alpha) gives the roll
 * angle inv(alpha)=t-atan(t). Enforce half a pitch of tooth at the pitch
 * circle and sample that circle explicitly, even on small pinions. */
static int tooth(Polar *out, float pitch, int teeth) {
    float phi=TAU/18, base=pitch*cosf(phi), module=2*pitch/teeth;
    float root=pitch-1.25f*module, tip=pitch+module;
    float half=TAU/(4*teeth)+tanf(phi)-phi;
    float low=sqrtf(hi(0,sq(root/base)-1)), high=sqrtf(sq(tip/base)-1);
    float mid=tanf(phi);
    int n=0;
    if (root<base) out[n++]=(Polar){-half,root};
    for (int j=0;j<=6;j++) {
        float t=j<3 ? low+(mid-low)*(j/3.f) : mid+(high-mid)*((j-3)/3.f);
        out[n++]=(Polar){t-atanf(t)-half,base*sqrtf(1+t*t)};
    }
    int flank=n;
    out[n++]=(Polar){0,tip};
    for (int j=flank-1;j>=0;j--) out[n++]=(Polar){-out[j].angle,out[j].r};
    return n;
}

/* Tooth zero points down local +X. The shaft is parallel to local Z.
 * Every adjacent pair of radial sections forms two annular faces and two
 * walls. There is no disk behind the axial bore. */
void r3d_draw_gear(float x, float y, float z, float pitch_r, float thickness,
                   int teeth, float phase_rad, float rx, float ry, float rz,
                   uint32_t fill_rgb, uint32_t wire_rgb, float fill_a, float wire_a) {
    if (!frame.pixels || !(pitch_r>0 && thickness>0) || teeth<6 || teeth>512) return;
    Vec center=v(x,y,z), eye=sub(frame.eye,center);
    Basis basis=rotation(rx,ry,rz);
    float half=.5f*thickness, bore=.23f*pitch_r;
    Vec end[2]={sub(center,mul(basis.z,half)),add(center,mul(basis.z,half))};
    int front=dot(basis.z,eye)>=0;
    Vec normal=mul(basis.z,front ? 1.f : -1.f);
    float alpha=sat(fill_a), power=sat(wire_a);
    int cap=dot(normal,eye)>half;
    uint32_t color=shade(normal,unit(sub(frame.eye,end[front])),fill_rgb,wire_rgb);
    Polar profile[17];
    int count=tooth(profile,pitch_r,teeth);
    GearSlice first={0}, previous={0};
    for (int i=0;i<=teeth*count;i++) {
        int j=i%count;
        GearSlice g;
        if (i==teeth*count) g=first;
        else {
            float a=phase_rad+TAU*(i/count)/(float)teeth+profile[j].angle;
            Vec radial=add(mul(basis.x,cosf(a)),mul(basis.y,sinf(a)));
            g.offset=mul(radial,profile[j].r);
            for (int k=0;k<2;k++) {
                g.outer[k]=camera(add(end[k],g.offset));
                g.inner[k]=camera(add(end[k],mul(radial,bore)));
            }
        }
        if (i==0) { previous=first=g; continue; }
        if (alpha>0) {
            if (cap)
                plate(previous.inner[front],previous.outer[front],g.outer[front],
                      g.inner[front],color,alpha);
            Vec n=unit(cross(sub(g.offset,previous.offset),basis.z));
            Vec view=sub(eye,mix(g.offset,previous.offset,.5f));
            if (dot(n,view)>0)
                plate(previous.outer[0],previous.outer[1],g.outer[1],g.outer[0],
                      shade(n,unit(view),fill_rgb,wire_rgb),alpha);
            Vec inward=mul(unit(add(unit(previous.offset),unit(g.offset))),-1);
            Vec shaft_view=add(eye,mul(inward,bore));
            if (dot(inward,shaft_view)>0)
                plate(previous.inner[0],previous.inner[1],g.inner[1],g.inner[0],
                      shade(inward,unit(shaft_view),fill_rgb,wire_rgb),alpha);
        }
        queue(previous.outer[front],g.outer[front],wire_rgb,power,.8f);
        queue(previous.outer[1-front],g.outer[1-front],wire_rgb,.5f*power,.72f);
        if (j==0 || j==count-1 || j==count/2-1 || j==count/2+1)
            queue(g.outer[0],g.outer[1],wire_rgb,.68f*power,.72f);
        previous=g;
    }
    Vec hub=end[front];
    hoop(hub,basis.x,basis.y,pitch_r,96,wire_rgb,.85f*power,.9f);
    hoop(hub,basis.x,basis.y,bore,64,wire_rgb,power,1.15f);
    hoop(hub,basis.x,basis.y,.34f*pitch_r,64,wire_rgb,.47f*power,.75f);
    /* Six timing marks rotate with the shaft. */
    for (int i=0;i<6;i++) {
        float a=phase_rad+i*(TAU/6);
        Vec d=mul(add(mul(basis.x,cosf(a)),mul(basis.y,sinf(a))),pitch_r);
        queue(camera(add(hub,mul(d,.38f))),camera(add(hub,mul(d,.54f))),
              wire_rgb,power*(i ? .4f : 1.f),i ? .75f : 1.5f);
    }
}

/* Local +X is anatomical left, +Z is forward. Joint angles are in degrees
 * from down. Flexion adds at the elbow and subtracts at the knee. A Blood
 * pose is one-shot and is also discarded at the next begin_frame. */
void r3d_joint_angles(float left_arm, float right_arm, float left_elbow, float right_elbow,
                      float left_leg, float right_leg, float left_knee, float right_knee) {
    float a[8]={left_arm,right_arm,left_elbow,right_elbow,left_leg,right_leg,left_knee,right_knee};
    frame.posed=0;
    for (int j=0;j<8;j++) {
        if (!isfinite(a[j])) return;
        frame.joint[j]=a[j];
    }
    frame.posed=1;
}

typedef struct {
    Vec base;
    Basis axes;
    float scale, yaw;
    uint32_t body, neon;
} Rig;

static inline Vec joint(const Rig *r, Vec p) {
    return add(r->base,mul(rotate(r->axes,p),r->scale));
}

static void armor(const Rig *r, Vec local, Vec size, float pitch, uint32_t color, float wire) {
    Vec p=joint(r,local), d=mul(size,r->scale);
    r3d_draw_box(p.x,p.y,p.z,d.x,d.y,d.z,pitch,r->yaw,0,color,r->neon,1,wire);
}

static void limb(const Rig *r, Vec a, Vec b, float radius, uint32_t color, float glow) {
    capsule(joint(r,a),joint(r,b),radius*r->scale,color,r->neon,1,glow);
}

static void seam(const Rig *r, Vec a, Vec b, float power, float radius) {
    queue(camera(joint(r,a)),camera(joint(r,b)),r->neon,power,radius);
}

static void bearing(const Rig *r, Vec center, float radius, uint32_t color) {
    Vec p=joint(r,center);
    r3d_draw_icosahedron(p.x,p.y,p.z,radius*r->scale,0,r->yaw,0,color,r->neon,1,.22f);
}

/* Lateral displacement reserves a portion of the segment length. */
static Vec reach(Vec start, float length, float angle, float lateral) {
    float d=sqrtf(hi(0,sq(length)-sq(lateral)));
    return add(start,v(lateral,-d*cosf(angle),d*sinf(angle)));
}

/* Direct C calls may omit the streamed angles. Match the rig's smoothstep
 * wave with 128 BPM as the default. One cycle spans two beats. */
static float pose_wave(float t) {
    float phase=fmodf(t,120.f/128.f)*(128.f/60.f);
    float u=1.f-fabsf((phase<0 ? phase+2 : phase)-1.f);
    return 2*u*u*(3-2*u)-1;
}

static void standard_pose(int id, float w, float angles[8]) {
    const float poses[6][8]={
        {26+10*w,39-12*w,69+10*w,57-13*w,3,-3,6,6},
        {-28*w,28*w,20+8*w,20-8*w,28*w,-28*w,8+32*hi(0,-w),8+32*hi(0,w)},
        {16,157,48,13,3,-3,6,6},
        {9,9,13,13,3,-3,6,6},
        {28+5*w,32-5*w,64-4*w,58+4*w,3,-3,6,6},
        {9,73,18,101,3,-3,6,6}
    };
    memcpy(angles,poses[id],sizeof poses[id]);
}

static void tablet(const Rig *r, Vec center, float t) {
    Vec p=joint(r,center);
    float tilt=-.42f;
    r3d_draw_box(p.x,p.y,p.z,.65f*r->scale,.34f*r->scale,.012f*r->scale,
                 tilt,r->yaw,0,0x08363c,r->neon,.44f,.98f);
    Vec local=add(center,v(0,-sinf(tilt)*.011f,cosf(tilt)*.011f));
    Vec up=v(0,cosf(tilt),sinf(tilt));
    for (int i=0;i<5;i++) {
        Vec start=add(add(local,v(-.27f,0,0)),mul(up,.10f-i*.05f));
        float w=.21f+.09f*sinf(i*2.f+t*2.7f);
        seam(r,start,add(start,v(w,0,0)),.72f,.7f);
    }
    Vec panel=add(local,v(.17f,0,0));
    hoop(joint(r,panel),r->axes.x,rotate(r->axes,up),.093f*r->scale,24,r->neon,.8f,.8f);
    seam(r,panel,add(panel,add(v(.08f*cosf(3*t),0,0),mul(up,.08f*sinf(3*t)))),1,1);
}

void r3d_draw_character(float x, float y, float z, float yaw, float scale, float t,
                        int pose_id, uint32_t body_rgb, uint32_t accent_rgb) {
    float a[8];
    int posed=frame.posed;
    frame.posed=0;
    if (!frame.pixels || !(scale>0) || !isfinite(scale) || !isfinite(yaw) ||
        !isfinite(t) || pose_id<0 || pose_id>5) return;
    float w=pose_wave(t);
    if (posed) memcpy(a,frame.joint,sizeof a);
    else standard_pose(pose_id,w,a);
    const float min_angle[4]={-45,0,-35,0}, max_angle[4]={170,145,100,135};
    for (int i=0;i<8;i++)
        a[i]=hi(min_angle[i/2],lo(max_angle[i/2],a[i]))*(TAU/360);

    const uint32_t joint_metal=0x17202b, glass=0x06121d;
    Rig rig={v(x,y,z),rotation(0,yaw,0),scale,yaw,body_rgb,accent_rgb};
    const Rig *r=&rig;
    /* Solve the pelvis offset from the planted foot. Moving the root keeps
     * the leg lengths fixed even when the opposite knee lifts. */
    Vec hip[2], knee[2], ankle[2];
    float floor_y=2;
    for (int i=0;i<2;i++) {
        float s=i ? -1.f : 1.f;
        hip[i]=v(s*.16f,.9f,0);
        knee[i]=reach(hip[i],.43f,a[4+i],s*.016f);
        ankle[i]=reach(knee[i],.4f,a[4+i]-a[6+i],s*(pose_id==3 ? .062f : .012f));
        floor_y=lo(floor_y,ankle[i].y-.07f);
    }
    rig.base.y-=floor_y*scale;
    for (int i=0;i<2;i++) {
        limb(r,hip[i],knee[i],.099f,r->body,.28f);
        limb(r,knee[i],ankle[i],.069f,joint_metal,.32f);
        limb(r,mix(knee[i],ankle[i],.24f),mix(knee[i],ankle[i],.68f),.09f,r->body,.47f);
        bearing(r,knee[i],.111f,joint_metal);
        armor(r,add(knee[i],v(0,0,.074f)),v(.124f,.138f,.063f),0,r->body,.39f);
        armor(r,add(ankle[i],v(0,-.01f,.058f)),v(.188f,.12f,.317f),0,joint_metal,.44f);
        armor(r,add(ankle[i],v(0,.026f,.12f)),v(.17f,.08f,.18f),.17f,r->body,.37f);
    }
    /* Segmented abdominal plates, articulated belt, breastplate and collar. */
    armor(r,v(0,.929f,0),v(.43f,.154f,.276f),0,joint_metal,.27f);
    armor(r,v(0,.955f,.146f),v(.14f,.075f,.036f),0,r->body,.83f);
    for (int i=0;i<3;i++)
        armor(r,v(0,1.055f+.07f*i,0),v(.32f+.027f*i,.065f,.249f),-.08f,joint_metal,.15f);
    armor(r,v(0,1.367f,0),v(.496f,.328f,.29f),0,r->body,.28f);
    bearing(r,v(0,1.31f,.083f),.221f,r->body);
    for (int i=0;i<2;i++) {
        float s=i ? -1.f : 1.f;
        seam(r,v(.207f*s,1.464f,.165f),v(.031f*s,1.325f,.30f),.9f,1.13f);
    }
    limb(r,v(0,1.516f,0),v(0,1.666f,0),.115f,joint_metal,.19f);
    /* Helmet, wraparound visor, temple fins and light bar. */
    float tilt=(pose_id==4 ? 15 : pose_id==2 ? -19 : -3*w)*(TAU/360);
    Vec head=v(0,1.79f,0);
    Basis nod=rotation(tilt,0,0);
    armor(r,head,v(.334f,.35f,.312f),tilt,r->body,.28f);
    armor(r,add(head,rotate(nod,v(0,.16f,-.015f))),v(.257f,.069f,.243f),tilt,joint_metal,.44f);
    armor(r,add(head,rotate(nod,v(0,.015f,.178f))),v(.35f,.133f,.051f),tilt,glass,.72f);
    for (int i=0;i<2;i++) {
        float s=i ? -1.f : 1.f;
        armor(r,add(head,rotate(nod,v(s*.179f,.005f,0))),v(.04f,.182f,.116f),tilt,joint_metal,.47f);
        seam(r,add(head,rotate(nod,v(s*.162f,.046f,.206f))),
             add(head,rotate(nod,v(0,.018f,.207f))),1.2f,1.65f);
    }

    Vec wrists[2];
    for (int i=0;i<2;i++) {
        float s=i ? -1.f : 1.f;
        Vec shoulder=v(s*.31f,1.43f,0);
        int salute=pose_id==5 && i==1;
        float spread=salute ? .196f : pose_id==4 ? .008f : .044f;
        Vec elbow=reach(shoulder,.37f,a[i],s*spread);
        float across=salute ? .263f : pose_id==4 ? .135f : pose_id==0 ? .086f : .008f;
        Vec wrist=reach(elbow,.35f,a[i]+a[2+i],-s*across);
        wrists[i]=wrist;
        limb(r,shoulder,elbow,.073f,joint_metal,.34f);
        bearing(r,shoulder,.14f,r->body);
        limb(r,elbow,wrist,.069f,joint_metal,.24f);
        limb(r,mix(elbow,wrist,.29f),mix(elbow,wrist,.76f),.082f,r->body,.5f);
        bearing(r,elbow,.087f,joint_metal);
        bearing(r,wrist,.086f,r->body);
        if (pose_id==2 && i==1)
            limb(r,wrist,reach(wrist,.135f,a[i]+a[2+i],0),.026f,r->body,.8f);
        if (salute)
            limb(r,wrist,v(-.086f,1.839f,.235f),.041f,r->body,.66f);
        if (pose_id==4)
            limb(r,wrist,add(wrist,v(0,0,.078f+.023f*sinf(12*t+i))),.022f,r->body,.58f);
    }
    if (pose_id==0 || pose_id==4) {
        Vec mid=mix(wrists[0],wrists[1],.5f);
        tablet(r,add(mid,v(0,.104f+.024f*sinf(4*t),.17f)),t);
    }
}
