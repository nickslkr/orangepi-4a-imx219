// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Nick Sl
/* 16-bit floats and no arrays on purpose: with 32-bit floats pass 1 spills registers and is several times slower.
 * GLES pipeline shared by the producer and the offline test. */
/* Pass 1: black level + 3x3 same-colour range filter on 2x2 Bayer quads -> RGBA16F (R, Gr, Gb, B).
 * then a recursive blend with the previous result where the quad did not change (u_tnr = weight, 1/threshold).
 * u_nr = (strength, var0, var1): noise variance = var0 + var1 * signal. GL_REPEAT keeps the Bayer phase at the edges. */
static const char *nr_src =
    "#version 310 es\n"
    "precision mediump float; precision highp int;\n"
    "layout(local_size_x = 8, local_size_y = 8) in;\n"
    "uniform mediump sampler2D src;\n"
    "uniform mediump sampler2D prev;\n"
    "uniform vec2 u_bl;\n"
    "uniform highp vec3 u_nr;\n"
    "uniform vec4 u_t;\n"
    "uniform float u_hp;\n"
    "layout(rgba16f, binding = 3) writeonly uniform mediump image2D imgQ;\n"
    "vec4 c, k, sv, sw;\n"
    "vec4 norm(vec4 t) { return t * u_bl.x - u_bl.y; }\n"
    "void tap(vec4 t, float g) {\n"
    "  vec4 d = t - c, e = d * k;\n"
    "  vec4 w = max(1.0 - e * e, 0.0) * g;\n"
    "  sv += w * d; sw += w;\n"
    "}\n"
    "void main() {\n"
    "  ivec2 q = ivec2(gl_GlobalInvocationID.xy);\n"
    "  if (q.y >= 540) return;\n"
    "  highp vec2 pos = vec2(2 * q + 1) / vec2(1920.0, 1080.0);\n"
    "  c = norm(textureGather(src, pos));\n"
    "  vec4 t0 = norm(textureGatherOffset(src, pos, ivec2(-2, 0)));\n"
    "  vec4 t1 = norm(textureGatherOffset(src, pos, ivec2( 2, 0)));\n"
    "  vec4 t2 = norm(textureGatherOffset(src, pos, ivec2( 0,-2)));\n"
    "  vec4 t3 = norm(textureGatherOffset(src, pos, ivec2( 0, 2)));\n"
    "  vec4 t4 = norm(textureGatherOffset(src, pos, ivec2(-2,-2)));\n"
    "  vec4 t5 = norm(textureGatherOffset(src, pos, ivec2( 2,-2)));\n"
    "  vec4 t6 = norm(textureGatherOffset(src, pos, ivec2(-2, 2)));\n"
    "  vec4 t7 = norm(textureGatherOffset(src, pos, ivec2( 2, 2)));\n"
    "  vec4 lo = min(min(min(t0, t1), min(t2, t3)), min(min(t4, t5), min(t6, t7)));\n"
    "  vec4 hi = max(max(max(t0, t1), max(t2, t3)), max(max(t4, t5), max(t6, t7)));\n"
    "  c = mix(c, clamp(c, lo, hi), u_hp);\n"
    "  vec4 cm = 0.25 * c + 0.125 * (t0 + t1 + t2 + t3) + 0.0625 * (t4 + t5 + t6 + t7);\n"
    "  highp vec4 ch = max(c, 0.0);\n"
    "  k = inversesqrt(u_nr.x * (u_nr.y + u_nr.z * ch));\n"
    "  sv = vec4(0.0); sw = vec4(1.0);\n"
    "  tap(t0, 1.0); tap(t1, 1.0); tap(t2, 1.0); tap(t3, 1.0);\n"
    "  tap(t4, 0.7); tap(t5, 0.7); tap(t6, 0.7); tap(t7, 0.7);\n"
    "  c = max(c + sv / sw, 0.0).wzxy; k = k.wzxy;\n"
    "  vec4 d = texelFetch(prev, q, 0) - c, e = d * k;\n"
    "  float w = clamp(2.0 - dot(e, e) * u_t.y, 0.0, 1.0);\n"
    "  if (u_t.z > 0.0) {\n"
    "    highp vec2 sz = vec2(960.0, 540.0), p0 = vec2(q) / sz, p1 = vec2(q + 1) / sz;\n"
    "    vec4 pm = 0.25 * (textureLod(prev, p0, 0.0) + textureLod(prev, vec2(p1.x, p0.y), 0.0)\n"
    "                    + textureLod(prev, vec2(p0.x, p1.y), 0.0) + textureLod(prev, p1, 0.0));\n"
    "    vec4 g = (pm - max(cm, 0.0).wzxy) * k;\n"
    "    w *= clamp(2.0 - dot(g, g) * u_t.z, 0.0, 1.0);\n"
    "  }\n"
    "  imageStore(imgQ, q, c + d * (u_t.x * w));\n"
    "}\n";

/* Pass 2: debayer + colour, 8x2 pixels (4 quads) per invocation */
static const char *cs_src =
    "#version 310 es\n"
    "precision mediump float; precision highp int;\n"
    "layout(local_size_x = 8, local_size_y = 8) in;\n"
    "uniform mediump sampler2D src;\n"
    "uniform vec3 u_gain;\n"
    "uniform mat3 u_ccm;\n"
    "uniform float u_gamma;\n"
    "layout(rgba8, binding = 0) writeonly uniform mediump image2D imgY;\n"
    "layout(rgba8, binding = 1) writeonly uniform mediump image2D imgU;\n"
    "layout(rgba8, binding = 2) writeonly uniform mediump image2D imgV;\n"
    "vec3 corr(float r, float g, float b) {\n"
    "  vec3 v = clamp(u_ccm * min(vec3(r, g, b) * u_gain, vec3(1.0)), 0.0, 1.0);\n"
    "  return pow(v, vec3(u_gamma));\n"
    "}\n"
    "float yv(vec3 p) { return dot(p, vec3(0.299, 0.587, 0.114)); }\n"
    "ivec2 g;\n"
    "vec4 Q(int i, int dy) { return texelFetch(src, ivec2(clamp(g.x * 4 + i, 0, 959), clamp(g.y + dy, 0, 539)), 0); }\n"
    "/* quads (x=R y=Gr z=Gb w=B): l/c/r = left/centre/right, u/d = up/down; returns Y of the 4 pixels, uv = chroma */\n"
    "vec4 quad(vec4 ul, vec4 u, vec4 l, vec4 c, vec4 r, vec4 d, vec4 dr, out vec2 uv) {\n"
    "  vec3 a = corr(c.x, 0.25 * (l.y + c.y + u.z + c.z), 0.25 * (ul.w + u.w + l.w + c.w));\n"
    "  vec3 b = corr(0.5 * (c.x + r.x), c.y, 0.5 * (u.w + c.w));\n"
    "  vec3 e = corr(0.5 * (c.x + d.x), c.z, 0.5 * (l.w + c.w));\n"
    "  vec3 f = corr(0.25 * (c.x + r.x + d.x + dr.x), 0.25 * (c.y + c.z + r.z + d.y), c.w);\n"
    "  vec3 m = 0.25 * (a + b + e + f);\n"
    "  uv = vec2(dot(m, vec3(-0.169, -0.331, 0.5)), dot(m, vec3(0.5, -0.419, -0.081))) + 0.5;\n"
    "  return vec4(yv(a), yv(b), yv(e), yv(f));\n"
    "}\n"
    "void main() {\n"
    "  g = ivec2(gl_GlobalInvocationID.xy);\n"
    "  if (g.x >= 240 || g.y >= 540) return;\n"
    "  ivec2 o = ivec2(g.x * 2, g.y * 2);\n"
    "  vec2 s0, s1, s2, s3;\n"
    "  vec4 u0 = Q(-1,-1), u1 = Q(0,-1), u2 = Q(1,-1), c0 = Q(-1,0), c1 = Q(0,0), c2 = Q(1,0), d1 = Q(0,1), d2 = Q(1,1);\n"
    "  vec4 y0 = quad(u0, u1, c0, c1, c2, d1, d2, s0);\n"
    "  vec4 u3 = Q(2,-1), c3 = Q(2,0), d3 = Q(2,1);\n"
    "  vec4 y1 = quad(u1, u2, c1, c2, c3, d2, d3, s1);\n"
    "  imageStore(imgY, o, vec4(y0.xy, y1.xy));\n"
    "  imageStore(imgY, o + ivec2(0, 1), vec4(y0.zw, y1.zw));\n"
    "  vec4 u4 = Q(3,-1), c4 = Q(3,0), d4 = Q(3,1);\n"
    "  y0 = quad(u2, u3, c2, c3, c4, d3, d4, s2);\n"
    "  vec4 c5 = Q(4,0), d5 = Q(4,1);\n"
    "  y1 = quad(u3, u4, c3, c4, c5, d4, d5, s3);\n"
    "  imageStore(imgY, o + ivec2(1, 0), vec4(y0.xy, y1.xy));\n"
    "  imageStore(imgY, o + ivec2(1, 1), vec4(y0.zw, y1.zw));\n"
    "  imageStore(imgU, g, vec4(s0.x, s1.x, s2.x, s3.x));\n"
    "  imageStore(imgV, g, vec4(s0.y, s1.y, s2.y, s3.y));\n"
    "}\n";

static GLuint nr_prog, main_prog, quad_tex[2];
static unsigned quad_cur;

static void nr_setup(GLuint prog, float blc) {
    GLuint cs = glCreateShader(GL_COMPUTE_SHADER);
    glShaderSource(cs, 1, &nr_src, NULL); glCompileShader(cs);
    GLint ok; glGetShaderiv(cs, GL_COMPILE_STATUS, &ok);
    if (!ok) { char l[4096]; glGetShaderInfoLog(cs, sizeof l, NULL, l); fprintf(stderr, "FATAL: nr shader: %s\n", l); exit(1); }
    main_prog = prog; nr_prog = glCreateProgram(); glAttachShader(nr_prog, cs); glLinkProgram(nr_prog);
    glGetProgramiv(nr_prog, GL_LINK_STATUS, &ok);
    if (!ok) { char l[4096]; glGetProgramInfoLog(nr_prog, sizeof l, NULL, l); fprintf(stderr, "FATAL: nr link: %s\n", l); exit(1); }
    /* noise model measured on raw_20261211 (analogue gain 232, digital 2x): var = 60 + 4.1 * (v - 64) DN^2 */
    float nrs = getenv("NR") ? atof(getenv("NR")) : 0;
    fprintf(stderr, "noise reduction: NR=%.2f\n", nrs);
    if (!(nrs > 1e-3f)) nrs = 1e-3f; /* 0 = off */
    glUseProgram(nr_prog);
    glUniform1i(glGetUniformLocation(nr_prog, "src"), 0);
    glUniform2f(glGetUniformLocation(nr_prog, "u_bl"), 65535.0f / (1023.0f - blc), blc / (1023.0f - blc));
    glUniform3f(glGetUniformLocation(nr_prog, "u_nr"), nrs, 6.5e-5f, 4.28e-3f);
    float tnr = getenv("TNR") ? atof(getenv("TNR")) : 0, tth = getenv("TNR_T") ? atof(getenv("TNR_T")) : 1.0f;
    if (!(tnr >= 0 && tnr <= 0.95f) || !(tth > 0)) { fprintf(stderr, "FATAL: TNR must be 0..0.95, TNR_T > 0\n"); exit(1); }
    fprintf(stderr, "temporal: TNR=%.2f TNR_T=%.2f\n", tnr, tth);
    glUniform1i(glGetUniformLocation(nr_prog, "prev"), 1);
    float tg = getenv("TNR_G") ? atof(getenv("TNR_G")) : 0;
    fprintf(stderr, "ghost guard: TNR_G=%.2f\n", tg);
    /* blend weight; 1/threshold of one quad and of the 3x3 mean, for a sum of 4 squares */
    glUniform4f(glGetUniformLocation(nr_prog, "u_t"), tnr, 0.25f * nrs / tth, tg > 0 ? 0.25f * nrs / (0.14f * tg) : 0, 0);
    int hp = getenv("HOTPIX") && atoi(getenv("HOTPIX"));
    fprintf(stderr, "hot pixel filter: %s\n", hp ? "on" : "off");
    glUniform1f(glGetUniformLocation(nr_prog, "u_hp"), hp ? 1.0f : 0.0f);
    static const GLfloat zero[4];
    GLuint fb; glGenFramebuffers(1, &fb); glBindFramebuffer(GL_FRAMEBUFFER, fb);
    glGenTextures(2, quad_tex);
    for (int i = 0; i < 2; i++) {
        glBindTexture(GL_TEXTURE_2D, quad_tex[i]);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA16F, W / 2, H / 2);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        /* start from black, not from uninitialised memory (NaN would stay in the history) */
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, quad_tex[i], 0);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) { fprintf(stderr, "FATAL: history fbo\n"); exit(1); }
        glClearBufferfv(GL_COLOR, 0, zero);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0); glDeleteFramebuffers(1, &fb);
    glUseProgram(prog);
    check_gl("nr_setup");
}

/* raw texture -> I420 images; the caller does glFinish() */
static void process_frame(GLuint raw_tex) {
    GLuint prev = quad_tex[quad_cur], cur = quad_tex[quad_cur ^= 1];
    glUseProgram(nr_prog);
    glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, prev);
    glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, raw_tex);
    glBindImageTexture(3, cur, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    glDispatchCompute(960 / 8, (540 + 7) / 8, 1);
    glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT);
    glUseProgram(main_prog); glBindTexture(GL_TEXTURE_2D, cur);
    glDispatchCompute(240 / 8, (540 + 7) / 8, 1);
    glMemoryBarrier(GL_ALL_BARRIER_BITS);
}
