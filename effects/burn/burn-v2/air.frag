// Combustion gas: x flame, y fuel vapour, z smoke, w haze, each advected by its own buoyant velocity.
uniform highp sampler2D gas;
uniform highp sampler2D source;
layout(location=0) out vec4 color;

float eddy(float x, float y, float t) {
    float q = x + 24.0 * sin(y * 0.023 + 2.0 * t) + 11.0 * n(x - 133.0, y, 39.0);
    float w = y + 28.0 * n(x + 45.0, y - 40.0 * t, 67.0);
    return n(q, w, 60.0) + 0.47 * n(x + y * 0.23 + 4.0 * t, y, 29.0) +
           0.166 * n(w - 18.0 * t, q, 13.5) + 0.058 * n(x + 22.0 * t, y, 6.4);
}

// Bilinear gas at a domain position (px). Zero outside the domain.
vec4 gas_at(float x, float y) {
    vec2 uv = (vec2(x, y) - FIELD_ORIGIN) / (FIELD_CELL * vec2(textureSize(gas, 0)));
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) return vec4(0.0);
    return textureLod(gas, uv, 0.0);
}

void main() {
    vec2 frag = gl_FragCoord.xy;
    vec4 g = texelFetch(gas, ivec2(frag), 0);
    vec4 fed = texelFetch(source, ivec2(frag), 0);
    vec2 pos = FIELD_ORIGIN + frag * FIELD_CELL;
    float x = pos.x;
    float y = pos.y;
    float cell = FIELD_CELL.x;

    // Still-air early out. Reach is 7 and 3 demo pixels, rounded up to whole cells.
    if (dot(g, vec4(1.0)) + fed.x + fed.y + fed.z < 0.0002) {
        float reach_far = ceil(7.0 / cell) * cell;
        float reach_near = ceil(3.0 / cell) * cell;
        vec4 sum = gas_at(x, y + reach_far) +
                   gas_at(x - reach_near, y + reach_far) +
                   gas_at(x + reach_near, y + reach_far) +
                   gas_at(x, y + reach_near) +
                   gas_at(x - reach_near, y + reach_near) +
                   gas_at(x + reach_near, y + reach_near);
        if (dot(sum, vec4(1.0)) < 0.00005) {
            color = vec4(0.0);
            return;
        }
    }

    float dt = FIELD_STEP / float(hypr_iterations);
    float t = FIELD_TIME - float(hypr_iterations - 1 - hypr_iteration) * dt;

    float yw = y + 540.0 * t;
    float drift = 111.0 * sin(3.13 * t + y * 0.009) + 56.0 +
                  130.0 * n(x + y * 0.29 - 12.0 * t, yw * 0.82, 104.0);
    float e = eddy(x, yw, t);
    float dx = eddy(x + 2.0, yw, t) - e;
    float dy = eddy(x, yw + 2.0, t) - e;
    float pull = 212.0 * n(x + 96.0, yw * 0.57, 41.0) + 88.0 * n(x, yw, 14.0);
    float vx = drift + dy * 2450.0 + 49.0 * n(x + y * 0.48, yw * 0.71, 26.0);
    float vy = -(562.0 + 152.0 * sat(g.x) + pull + dx * 2370.0);

    vec4 sample_back = gas_at(x - vx * dt, y - vy * dt);
    float carried = sample_back.x;
    float heat = 1.0 + 0.78 * n(x - 70.0 * t, y + t * 477.0, 33.0) +
                 0.49 * n(x + 91.0 * t, y + 540.0 * t, 13.0);
    float gain = sat((fed.x * 1.34 + fed.y * 0.39) * heat);
    // Flames that cool slower rise higher.
    float plume = max(fire_size, 0.05);
    float lit = sat(2.0 * fire_size);
    float cooled = max(0.0, carried - dt * (2.92 + 1.66 * carried) / plume);
    float inject = sat(gain * 0.78 + fed.x * 0.48);
    float flame = mix(cooled, 1.49, sat(inject * inject * dt * 46.0) * lit);

    float u = x - dt * (drift * 0.83 + dy * 1340.0 + 114.0 * n(x + 157.0, 577.0 * t + y, 27.0));
    float v = y + dt * (673.0 + 177.0 * n(x - 121.0, yw * 0.52, 22.0) + dx * 1630.0);
    float vapour = max(0.0, gas_at(u, v).y - 3.86 * dt / plume);
    float feed = sat(fed.x + 0.63 * fed.y);
    float fuel = mix(vapour, 1.22, sat(dt * 61.0 * feed * feed) * lit);

    float wy = y + 202.0 * t;
    float dxs = n(x, wy, 43.0) + 0.52 * n(x + 31.0 * t, wy, 20.0) + 0.27 * n(x, wy, 8.0);
    float dys = n(x + 337.0, wy, 36.0) + 0.39 * n(x + 40.0 * t, wy, 12.0);
    vec4 cloud = gas_at(x - (66.0 + dxs * 124.0 + drift * 0.18) * dt,
        y + (192.0 + 102.0 * dys + sat(g.z) * 87.0) * dt);
    float smoke = cloud.z * exp(-2.05 * dt) + dt * (fed.z * 2.83 + 0.41 * sat(flame * 2.0));
    float haze = cloud.w * exp(-2.25 * dt) + dt * fed.z * 1.76;

    color = vec4(flame, fuel, smoke, haze);
}
