// Authentic Windows 7 Aero Frosted Crystal Secondary Transport Orb (POV-Ray 3.7)
// Render with +UA for clean alpha transparency. Define Declare=ACTIVE=1 for emerald/aqua active state.
#version 3.7;
global_settings {
  assumed_gamma 1.0
  max_trace_level 14
}

#ifndef (ACTIVE)
  #declare ACTIVE = 0;
#end

camera {
  orthographic
  location <0, 0, -4.5>
  look_at  <0, 0, 0>
  right <2.24, 0, 0>
  up    <0, 2.24, 0>
}

light_source { <-0.5,  3.6, -4.2> color rgb <1.05, 1.14, 1.24> }
light_source { < 1.8,  2.2, -3.5> color rgb <0.40, 0.58, 0.75> }
light_source { < 0.0, -3.0, -2.4> color rgb <0.35, 0.78, 0.96> }

// Smooth overhead softbox reflection sphere (no flat CSG shelf!)
sphere {
  <0, 2.85, -2.55>, 1.65
  no_image
  no_shadow
  pigment { color rgb <1.70, 1.88, 2.05> }
  finish { ambient 0.90 diffuse 0 }
}

// 1) Brushed steel-blue outer bezel ring
torus {
  0.985, 0.050
  rotate <90, 0, 0>
  texture {
    pigment {
      #if (ACTIVE > 0)
        color rgb <0.05, 0.36, 0.22>
      #else
        color rgb <0.16, 0.38, 0.58>
      #end
    }
    finish {
      ambient 0.22
      diffuse 0.50
      metallic
      specular 0.92
      roughness 0.04
      reflection { 0.26, 0.62 }
    }
  }
}

// 2) Crisp inner white specular rim
torus {
  0.935, 0.020
  rotate <90, 0, 0>
  translate <0, 0, -0.02>
  texture {
    pigment { color rgb <0.92, 0.98, 1.00> }
    finish {
      ambient 0.74
      diffuse 0.35
      specular 0.90
      roughness 0.02
    }
  }
}

// 3) Frosted crystal core with clean 50% horizontal split-gloss horizon
sphere {
  <0, 0, 0.14>, 0.92
  scale <1, 1, 0.38>
  pigment {
    gradient y
    #if (ACTIVE > 0)
      color_map {
        [0.00 color rgb <0.40, 0.98, 0.74>]
        [0.24 color rgb <0.10, 0.74, 0.48>]
        [0.49 color rgb <0.05, 0.50, 0.34>]
        [0.51 color rgb <0.22, 0.78, 0.56>]
        [0.82 color rgb <0.58, 0.93, 0.78>]
        [1.00 color rgb <0.88, 0.99, 0.94>]
      }
    #else
      color_map {
        [0.00 color rgb <0.84, 0.95, 1.00>]
        [0.24 color rgb <0.64, 0.84, 0.96>]
        [0.49 color rgb <0.50, 0.74, 0.90>]
        [0.51 color rgb <0.74, 0.90, 0.98>]
        [0.84 color rgb <0.90, 0.97, 1.00>]
        [1.00 color rgb <0.98, 1.00, 1.00>]
      }
    #end
    scale 1.84
    translate -0.92*y
  }
  finish {
    ambient 0.62
    diffuse 0.45
    phong 0.35
    phong_size 32
  }
}

// 4) Outer refractive crystal glass dome (ior 1.45, fresnel on)
sphere {
  <0, 0, 0>, 0.945
  scale <1, 1, 0.48>
  texture {
    pigment { color rgbt <0.90, 0.98, 1.0, 0.91> }
    finish {
      ambient 0.03
      diffuse 0.06
      phong 1.05
      phong_size 115
      specular 0.92
      roughness 0.016
      reflection { 0.08, 0.72 fresnel on }
    }
  }
  interior { ior 1.45 }
}
