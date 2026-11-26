layout(location = 0) out vec4 color;

void main() {
    color = vec4(meniscus_color.rgb * meniscus_color.a, meniscus_color.a);
}
