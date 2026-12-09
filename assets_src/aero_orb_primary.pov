// Authentic Windows Media Player 11/12 Glowing Cyan-Blue Aero Glass Play/Pause Orb (POV-Ray 3.7)
// Render with +UA for clean alpha transparency. Define Declare=HOVER=1 for luminous hover state.
#version 3.7;
global_settings {
  assumed_gamma 1.0
  max_trace_level 14
}

#ifndef (HOVER)
  #declare HOVER = 0;
#end

camera {
  orthographic
  location <0, 0, -4.5>
  look_at  <0, 0, 0>
  right <2.22, 0, 0>
  up    <0, 2.22, 0>
}

// Studio key + cyan bottom bounce lighting
light_source { <-0.5,  3.8, -4.2> color rgb <1.05, 1.15, 1.25> }
light_source { < 1.8,  2.2, -3.5> color rgb <0.35, 0.55, 0.75> }
light_source { < 0.0, -3.2, -2.4> color rgb <0.10, 0.92, 1.20> }

// Smooth overhead softbox reflection card (produces clean WMP dome specular glint, no hard edges)
sphere {
  <0, 2.85, -2.55>, 1.65
  no_image
  no_shadow
  pigment { color rgb <1.75, 1.95, 2.15> }
  finish { ambient 0.90 diffuse 0 }
}

// Lower cyan-aqua luminous bounce card (visible only in reflections)
sphere {
  <0, -2.8, -2.0>, 1.55
  no_image
  no_shadow
  pigment { color rgb <0.06, 1.55, 2.00> * (1.0 + 0.35 * HOVER) }
  finish { ambient 0.95 diffuse 0 }
}

// 1) Crisp dark sapphire-steel outer bezel ring
torus {
  0.985, 0.050
  rotate <90, 0, 0>
  texture {
    pigment { color rgb <0.03, 0.18, 0.38> }
    finish {
      ambient 0.20
      diffuse 0.52
      metallic
      specular 0.95
      roughness 0.035
      reflection { 0.25, 0.65 }
    }
  }
}

// 2) Crisp 1px inner ice-white specular rim ring
torus {
  0.935, 0.020
  rotate <90, 0, 0>
  translate <0, 0, -0.02>
  texture {
    pigment { color rgb <0.82, 0.95, 1.00> }
    finish {
      ambient 0.72
      diffuse 0.35
      specular 0.95
      roughness 0.02
    }
  }
}

// 3) Rich WMP 11/12 deep-sapphire-to-luminous-cyan gel core (gives high contrast for white Play/Pause glyph!)
sphere {
  <0, 0, 0.14>, 0.92
  scale <1, 1, 0.38>
  pigment {
    gradient y
    color_map {
      [0.00 color rgb <0.28, 0.96, 1.00> * (1.0 + 0.14 * HOVER)]
      [0.18 color rgb <0.04, 0.72, 0.98> * (1.0 + 0.16 * HOVER)]
      [0.44 color rgb <0.01, 0.28, 0.64> * (1.0 + 0.22 * HOVER)]
      [0.495 color rgb <0.01, 0.22, 0.52> * (1.0 + 0.24 * HOVER)]
      // Iconic crisp 50% horizontal split-gloss horizon!
      [0.505 color rgb <0.08, 0.44, 0.80> * (1.0 + 0.20 * HOVER)]
      [0.72 color rgb <0.18, 0.62, 0.92> * (1.0 + 0.14 * HOVER)]
      [0.92 color rgb <0.48, 0.84, 0.98>]
      [1.00 color rgb <0.78, 0.95, 1.00>]
    }
    scale 1.84
    translate -0.92*y
  }
  finish {
    ambient 0.54 + 0.14 * HOVER
    diffuse 0.52
    phong 0.35
    phong_size 35
  }
}

// 4) Outer physically refractive crystal glass dome (ior 1.48, fresnel on)
sphere {
  <0, 0, 0>, 0.945
  scale <1, 1, 0.48>
  texture {
    pigment { color rgbt <0.82, 0.96, 1.0, 0.91> }
    finish {
      ambient 0.03
      diffuse 0.06
      phong 1.15
      phong_size 120
      specular 1.0
      roughness 0.016
      reflection { 0.08, 0.72 fresnel on }
    }
  }
  interior { ior 1.48 }
}
