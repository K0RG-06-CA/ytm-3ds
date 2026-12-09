// Authentic 2000s Windows Media Player 11/12 Glowing Aero Glass Play Orb (POV-Ray 3.7)
#version 3.7;
global_settings {
  assumed_gamma 1.0
  max_trace_level 12
}

camera {
  orthographic
  location <0, 0, -4.0>
  look_at  <0, 0, 0>
  right <2.35, 0, 0>
  up    <0, 2.35, 0>
}

// Studio softbox lighting for authentic 2000s glossy dome highlight
light_source { <-1.8, 3.2, -3.5> color rgb <1.4, 1.45, 1.5> }
light_source { < 1.8, 2.6, -3.0> color rgb <0.8, 0.95, 1.1> }
light_source { < 0.0, -2.5, -2.0> color rgb <0.2, 0.95, 1.2> }

// Overhead bright white curved reflection card (visible only in reflections, not camera!)
sphere {
  <0, 2.4, -2.2>, 1.65
  no_image
  no_shadow
  pigment { color rgb <2.2, 2.4, 2.5> }
  finish { ambient 1.0 diffuse 0 }
}

// Lower aqua bounce card (visible only in reflections)
sphere {
  <0, -2.6, -1.6>, 1.4
  no_image
  no_shadow
  pigment { color rgb <0.15, 1.6, 1.9> }
  finish { ambient 1.0 diffuse 0 }
}

// Outer chrome/glass bezel ring
torus {
  0.96, 0.075
  rotate <90, 0, 0>
  texture {
    pigment { color rgb <0.12, 0.36, 0.56> }
    finish {
      ambient 0.25
      diffuse 0.5
      metallic
      specular 0.9
      roughness 0.04
      reflection { 0.35, 0.75 }
    }
  }
}

// Inner luminous sapphire-to-turquoise gel core
sphere {
  <0, 0, 0.08>, 0.88
  scale <1, 1, 0.42>
  pigment {
    gradient y
    color_map {
      [0.00 color rgb <0.35, 0.96, 1.00>]
      [0.32 color rgb <0.02, 0.62, 0.96>]
      [0.52 color rgb <0.01, 0.34, 0.68>]
      [0.82 color rgb <0.04, 0.52, 0.88>]
      [1.00 color rgb <0.55, 0.90, 1.00>]
    }
    scale 1.8
    translate -0.9*y
  }
  finish {
    ambient 0.55
    diffuse 0.65
    phong 0.8
    phong_size 40
  }
}

// Outer refractive crystal glass dome
sphere {
  <0, 0, 0>, 0.94
  scale <1, 1, 0.52>
  texture {
    pigment { color rgbt <0.85, 0.96, 1.0, 0.86> }
    finish {
      ambient 0.05
      diffuse 0.08
      phong 1.6
      phong_size 95
      specular 1.2
      roughness 0.015
      reflection { 0.12, 0.88 fresnel on }
    }
  }
  interior { ior 1.48 }
}
