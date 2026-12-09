// Authentic 2000s Windows 7 Aero Frosted Crystal Glass Orb (POV-Ray 3.7)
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

light_source { <-1.8, 3.2, -3.5> color rgb <1.4, 1.45, 1.5> }
light_source { < 1.8, 2.6, -3.0> color rgb <0.9, 0.98, 1.05> }
light_source { < 0.0, -2.5, -2.0> color rgb <0.6, 0.85, 1.0> }

// Overhead studio softbox card (reflections only)
sphere {
  <0, 2.35, -2.1>, 1.65
  no_image
  no_shadow
  pigment { color rgb <2.3, 2.4, 2.5> }
  finish { ambient 1.0 diffuse 0 }
}

// Outer brushed steel-blue bezel ring
torus {
  0.96, 0.07
  rotate <90, 0, 0>
  texture {
    pigment { color rgb <0.22, 0.45, 0.64> }
    finish {
      ambient 0.25
      diffuse 0.55
      metallic
      specular 0.9
      roughness 0.04
      reflection { 0.35, 0.7 }
    }
  }
}

// Inner frosted ice-blue gel core
sphere {
  <0, 0, 0.08>, 0.88
  scale <1, 1, 0.42>
  pigment {
    gradient y
    color_map {
      [0.00 color rgb <0.85, 0.96, 1.00>]
      [0.40 color rgb <0.62, 0.84, 0.96>]
      [0.52 color rgb <0.48, 0.74, 0.90>]
      [0.85 color rgb <0.78, 0.92, 0.99>]
      [1.00 color rgb <0.97, 0.99, 1.00>]
    }
    scale 1.8
    translate -0.9*y
  }
  finish {
    ambient 0.62
    diffuse 0.55
    phong 0.7
    phong_size 40
  }
}

// Outer refractive crystal glass dome
sphere {
  <0, 0, 0>, 0.94
  scale <1, 1, 0.52>
  texture {
    pigment { color rgbt <0.92, 0.98, 1.0, 0.86> }
    finish {
      ambient 0.05
      diffuse 0.08
      phong 1.5
      phong_size 95
      specular 1.1
      roughness 0.015
      reflection { 0.10, 0.85 fresnel on }
    }
  }
  interior { ior 1.45 }
}
