// Authentic 2007-2009 Frutiger Aero Aurora & Refractive Glass Bubbles (POV-Ray 3.7)
// Target: Nintendo 3DS Bottom Screen (320x240)
#version 3.7;
global_settings {
  assumed_gamma 1.0
  max_trace_level 14
}

camera {
  location <0, -0.1, -5.4>
  look_at  <0, 0.0, 0>
  angle 46
  right x * image_width / image_height
}

light_source { <-4.5,  6.0, -5.0> color rgb <0.95, 1.05, 1.15> }
light_source { < 5.0, -3.0, -4.0> color rgb <0.22, 0.72, 0.68> }
light_source { < 0.0,  6.5,  3.0> color rgb <0.40, 0.62, 0.78> }

// Matching lower-screen Aero sky dome (deeper blue-teal at top/bottom to anchor the glass bars)
sky_sphere {
  pigment {
    gradient y
    color_map {
      [0.00 color rgb <0.02, 0.20, 0.42>]
      [0.22 color rgb <0.03, 0.40, 0.66>]
      [0.46 color rgb <0.12, 0.66, 0.86>]
      [0.62 color rgb <0.22, 0.80, 0.76>]
      [0.78 color rgb <0.10, 0.62, 0.78>]
      [1.00 color rgb <0.02, 0.24, 0.48>]
    }
    scale 2.0
    translate -1.0*y
  }
}

// Sweeping smooth aurora ribbon
isosurface {
  function {
    abs(y - (0.45 * sin(x * 0.58 - 0.3) + 0.20 * cos(z * 0.45) - 0.35)) - 0.032
  }
  contained_by { box { <-5.5, -2.4, 0.6>, <5.5, 2.2, 4.8> } }
  accuracy 0.004
  max_gradient 2.8
  texture {
    pigment {
      gradient x
      color_map {
        [0.00 color rgbt <0.05, 0.52, 0.88, 0.76>]
        [0.35 color rgbt <0.18, 0.82, 0.86, 0.62>]
        [0.68 color rgbt <0.28, 0.88, 0.58, 0.64>]
        [1.00 color rgbt <0.06, 0.48, 0.84, 0.78>]
      }
      scale 9
      translate -4.5*x
    }
    finish {
      ambient 0.26
      diffuse 0.40
      specular 0.72
      roughness 0.045
      reflection { 0.05, 0.30 fresnel on }
    }
  }
  interior { ior 1.34 }
  rotate <12, 6, 8>
  translate <0, -0.1, 1.4>
}

#macro AeroBubble(Pos, Rad, Tint)
  sphere {
    Pos, Rad
    texture {
      pigment { color rgbt <Tint.x, Tint.y, Tint.z, 0.88> }
      finish {
        ambient 0.04
        diffuse 0.08
        phong 1.35
        phong_size 160
        specular 1.1
        roughness 0.010
        reflection { 0.06, 0.82 fresnel on }
      }
    }
    interior {
      ior 1.45
      dispersion 1.016
      dispersion_samples 7
      fade_distance Rad * 3.0
      fade_power 2
      fade_color Tint
    }
  }
#end

// Bubbles placed along the perimeter so they shimmer behind the Aero tab bar, margins, and transport bar
AeroBubble(<-2.05,  1.12, -0.45>, 0.44, <0.64, 0.94, 1.00>)
AeroBubble(< 2.02,  1.05, -0.35>, 0.50, <0.60, 0.96, 0.94>)
AeroBubble(<-1.98, -1.05, -0.50>, 0.42, <0.50, 0.94, 0.84>)
AeroBubble(< 1.95, -1.08, -0.40>, 0.46, <0.62, 0.95, 1.00>)
AeroBubble(<-1.42, -1.25, -0.80>, 0.18, <0.72, 0.98, 0.96>)
AeroBubble(< 1.35,  1.25, -0.75>, 0.20, <0.68, 0.98, 0.88>)
AeroBubble(< 0.05, -1.28, -0.60>, 0.22, <0.60, 0.96, 1.00>)
