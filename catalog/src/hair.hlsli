// Hair, for the pictures of this program that show a player (owner 2026-12-24: the quality bar of the players is Character Creator 5). A hair is a thin glass rod with colour in it. It has no
// bright side as a leaf has, but two shines that run across the locks as bands: a white one from its skin, moved a little to the root, and a wide one in its own colour from its inside, moved to
// the tip; and light from behind shines through it. After Marschner and others 2003, in the short form games use (Karis 2016).
// The mesh: its tangent is the way of the hair from root to tip, its normal that of the lock. No textures and no constants here: include it and call it. Linear light.
#ifndef HAIR_HLSLI
#define HAIR_HLSLI

float hair_bell(float width, float x) { return exp(-.5 * x * x / (width * width)) / (2.5066283 * width); }

// Another number, 0 to 1, for each hair: its place in the picture of colours, which has two rows for each line of hairs.
float hair_own(float2 uv) { return frac(uv.x * 977.3 + uv.y * .37); }

static float3 HAIR_BANDS = 1;   // the white shine, the coloured one, what comes through: more than 1 under the many wide lamps of a portrait, which draw the bands out
static float HAIR_DYE = 0;      // how much deeper in the colour of the hair the coloured shine is: the light has gone through the hair more than once

// What a lamp gives, to be multiplied by its light and by the part of it that is seen. t: the way of the hair; n: of the lock; rough: how wide the bands are; own: hair_own.
float3 hair_lamp(float3 t, float3 n, float3 v, float3 l, float3 colour, float rough, float own) {
    const float tl = dot(t, l), tv = dot(t, v), sum = tl + tv, wide = clamp(rough * rough, .06, 1), lean = (own - .5) * .10;
    const float cosL = sqrt(saturate(1 - tl * tl)), cosV = sqrt(saturate(1 - tv * tv));
    const float3 lp = (l - t * tl) / max(cosL, 1e-3), vp = (v - t * tv) / max(cosV, 1e-3), dye = max(colour, 1e-4);
    const float turned = clamp(dot(lp, vp), -1, 1), half_ = sqrt(saturate(.5 + .5 * turned)), vh = saturate(dot(v, normalize(l + v)));
    const float fresnel = .046 + .954 * pow(1 - vh, 5), grey = dot(dye, 1 / 3.);
    const float lit = saturate(dot(n, l) * .75 + .35) * grey / (grey + .012);   // a hair that lies deep comes with a darker colour: the light has gone through others before it, so it shines less too
    float3 sum_ = HAIR_BANDS.x * hair_bell(wide * .9, sum + .07 + lean) * .11 * half_ * fresnel * lit;                                   // from its skin
    sum_ += HAIR_BANDS.y * hair_bell(wide * 2, sum - .10 + lean) * .5 * pow(dye, .75 + HAIR_DYE) * exp(3.2 * turned - 3.4) * .7 * lit;              // in, mirrored at the back, out again
    sum_ += HAIR_BANDS.z * hair_bell(wide * 1.5, sum - .035 + lean) * .5 * pow(dye, .5 / max(half_, .3)) * exp(-3.65 * turned - 3.98) * .9;   // straight through, seen against the light
    sum_ += colour / 3.14159265 * lerp(saturate(dot(n, l) * .6 + .4), cosL * saturate(dot(vp, l) * .5 + .5), .4);         // thrown about between the hairs
    return max(sum_, 0) * lerp(.6, 1, cosV);
}

// Hair of the second kind ({"hair": 2}): its ORM picture says more of each hair. way: from root (0) to tip (1), its green; own: the number of the hair, its blue.
struct Strand { float way, own; };

// How open a place lies inside the whole mass, 1 at its outside: the last number of the tangent, which hair needs for nothing else. The tool that lays the cards counts it (Pipeline/hair/long_hair.py); hair without it has 1 there.
// Between two locks one looks into the dark: without this all hair of one colour is one flat grey.
float hair_open(float w) { return abs(w); }
// The same depth for the light that is thrown about from hair to hair: dark hair swallows it on the way, pale hair hands it on, so that the inside of a white mane is no dark slit. Not for the shines, which are the light of one hair.
float hair_deep(float open, float3 colour) { return pow(max(open, 1e-4), 1 - .85 * saturate(dot(colour, float3(.2126, .7152, .0722)))); }

// Two shines whose places differ from hair to hair, a darker root, and light that comes through thin ends. look: the first shine, the second, what is mirrored of the light round about, how far the number moves the shines. open: hair_open; it is in the result.
float3 hair_lamp_strand(float3 t, float3 n, float3 v, float3 l, float3 colour, float rough, Strand s, float4 look, float open) {
    const float lean = (s.own - .5) * look.w, other = frac(s.own * 7.31);
    const float tl = dot(t, l), tv = dot(t, v), sum = tl + tv, wide = clamp(rough * rough, .03, 1);
    const float cosL = sqrt(saturate(1 - tl * tl)), cosV = sqrt(saturate(1 - tv * tv));
    const float3 lp = (l - t * tl) / max(cosL, 1e-3), vp = (v - t * tv) / max(cosV, 1e-3), dye = max(colour, 1e-4);
    const float turned = clamp(dot(lp, vp), -1, 1), half_ = sqrt(saturate(.5 + .5 * turned)), vh = saturate(dot(v, normalize(l + v)));
    const float fresnel = .046 + .954 * pow(1 - vh, 5), lit = saturate(dot(n, l) * .8 + .25) * lerp(.35, 1, smoothstep(0, .18, s.way));   // little shine where the hairs leave the skin
    float3 sum_ = HAIR_BANDS.x * look.x * hair_bell(wide * .9, sum + .07 + lean) * .25 * half_ * fresnel * lit;
    sum_ += HAIR_BANDS.y * look.y * hair_bell(wide * 2, sum - .12 + lean * 1.4) * .5 * pow(dye, .6 + HAIR_DYE) * exp(3.2 * turned - 3.4) * lit * lerp(.25, 1.75, other);   // in the colour of the hair, and stronger on some hairs than on others
    sum_ += HAIR_BANDS.z * hair_bell(wide * 1.5, sum - .035 + lean) * .5 * pow(dye, .5 / max(half_, .3)) * exp(-3.65 * turned - 3.98) * lerp(1, 1.8, s.way);   // straight through, most at the ends
    sum_ = sum_ * open + hair_deep(open, colour) * colour / 3.14159265 * lerp(saturate(dot(n, l) * .6 + .4), cosL * saturate(dot(vp, l) * .5 + .5), .4);
    return max(sum_, 0) * lerp(.6, 1, cosV);
}
// The light round about, mirrored by the hairs: without it a lock in the shade is one black surface. below, above: that light from the floor and from the sky.
float3 hair_round_strand(float3 t, float3 n, float3 v, float3 below, float3 above, float hollow, Strand s, float4 look) {
    const float3 across = normalize(n - t * dot(n, t) + 1e-4 * v), r = reflect(-v, across);
    const float3 from = lerp(below, above, smoothstep(-.4, .8, r.y + (s.own - .5) * look.w * 2));
    return look.z * from * (.05 + .35 * pow(1 - saturate(dot(across, v)), 4)) * hollow * lerp(.3, 1, smoothstep(0, .18, s.way)) * lerp(.5, 1.5, frac(s.own * 3.7));
}

#endif
