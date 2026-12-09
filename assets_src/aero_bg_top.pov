// Authentic 2007-2009 Frutiger Aero Aurora & Refractive Glass Bubbles (POV-Ray 3.7)
// Target: Nintendo 3DS Top Screen (400x240)
#version 3.7;
global_settings {
  assumed_gamma 1.0
  max_trace_level 14
}

camera {
  location <0, 0.15, -5.6>
  look_at  <0, 0.0, 0>
  angle 46
  right x * image_width / image_height
}

// Balanced studio sky lighting (calibrated so highlights sparkle without clipping to flat white)
light_source { <-5.0,  6.5, -5.0> color rgb <0.95, 1.05, 1.15> }
light_source { < 5.5, -2.5, -4.0> color rgb <0.25, 0.72, 0.65> }
light_source { < 0.0,  7.0,  3.0> color rgb <0.45, 0.65, 0.80> }

// Luminous Windows Vista / Windows 7 Frutiger Aero sky dome
// Deep cerulean top -> vivid sky blue -> fresh cyan horizon -> spring emerald/teal lower glow
sky_sphere {
  pigment {
    gradient y
    color_map {
      [0.00 color rgb <0.02, 0.24, 0.44>]
      [0.24 color rgb <0.04, 0.44, 0.68>]
      [0.44 color rgb <0.10, 0.64, 0.84>]
      [0.56 color rgb <0.28, 0.82, 0.82>]
      [0.68 color rgb <0.18, 0.74, 0.56>]
      [0.84 color rgb <0.06, 0.46, 0.66>]
      [1.00 color rgb <0.02, 0.20, 0.46>]
    }
    scale 2.0
    translate -1.0*y
  }
}

// Soft curved Aurora Glass Ribbon 1 (Emerald -> Aqua -> Sky Cyan, smooth cosine sheet)
#declare AuroraSheet1 = pigment {
  gradient x
  color_map {
    [0.00 color rgbt <0.04, 0.48, 0.86, 0.78>]
    [0.28 color rgbt <0.12, 0.78, 0.88, 0.62>]
    [0.55 color rgbt <0.26, 0.88, 0.58, 0.60>]
    [0.82 color rgbt <0.10, 0.70, 0.90, 0.68>]
    [1.00 color rgbt <0.04, 0.42, 0.78, 0.82>]
  }
  scale 10
  translate -5*x
};

// Large smooth curved backdrop wave (thin curved shell, never clips box walls)
isosurface {
  function {
    abs(y - (0.55 * sin(x * 0.52 + 0.5) + 0.25 * cos(z * 0.4) - 0.55)) - 0.035
  }
  contained_by { box { <-6.5, -2.6, 0.4>, <6.5, 2.2, 4.8> } }
  accuracy 0.004
  max_gradient 2.8
  texture {
    pigment { AuroraSheet1 }
    finish {
      ambient 0.28
      diffuse 0.42
      specular 0.75
      roughness 0.045
      reflection { 0.05, 0.32 fresnel on }
    }
  }
  interior { ior 1.34 }
  rotate <16, -6, -9>
  translate <0, -0.25, 1.3>
}

// Secondary sweeping turquoise-lime aurora veil
isosurface {
  function {
    abs(y - (0.48 * cos(x * 0.46 - 0.9) - 0.18 * sin(z * 0.45) + 0.45)) - 0.028
  }
  contained_by { box { <-6.5, -2.0, 1.2>, <6.5, 2.8, 5.5> } }
  accuracy 0.004
  max_gradient 2.6
  texture {
    pigment {
      gradient x
      color_map {
        [0.00 color rgbt <0.18, 0.84, 0.96, 0.84>]
        [0.40 color rgbt <0.45, 0.96, 0.86, 0.70>]
        [0.72 color rgbt <0.32, 0.90, 0.62, 0.72>]
        [1.00 color rgbt <0.14, 0.68, 0.94, 0.86>]
      }
      scale 10
      translate -5*x
    }
    finish {
      ambient 0.24
      diffuse 0.35
      specular 0.85
      roughness 0.03
      reflection { 0.06, 0.38 fresnel on }
    }
  }
  interior { ior 1.36 }
  rotate <-12, 8, 11>
  translate <0.2, 0.35, 1.9>
}

// Subtle luminous sun-bokeh orb far in upper-right distance (adds depth without blowing out)
sphere {
  <2.8, 1.85, 5.8>, 1.15
  no_shadow
  pigment {
    spherical
    color_map {
      [0.00 color rgbt <0.55, 0.95, 1.00, 1.00>]
      [0.45 color rgbt <0.65, 0.98, 0.96, 0.82>]
      [0.85 color rgbt <0.85, 1.00, 0.98, 0.55>]
      [1.00 color rgbt <0.96, 1.00, 1.00, 0.42>]
    }
    scale 1.15
    translate <2.8, 1.85, 5.8>
  }
  finish { ambient 0.65 diffuse 0 }
}

// Physically raytraced refractive glass bubbles / water droplets (ior 1.45, fresnel on)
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
      dispersion 1.018
      dispersion_samples 7
      fade_distance Rad * 3.0
      fade_power 2
      fade_color Tint
    }
  }
#end

// Foreground & mid-ground glass bubbles framing the edges of the 400x240 viewport
AeroBubble(<-2.55,  1.08, -0.55>, 0.52, <0.62, 0.94, 1.00>)
AeroBubble(<-1.85,  0.62, -0.95>, 0.21, <0.70, 0.98, 0.95>)
AeroBubble(<-2.72, -0.92, -0.35>, 0.40, <0.48, 0.94, 0.82>)
AeroBubble(<-1.95, -1.18, -0.85>, 0.16, <0.72, 0.96, 1.00>)

AeroBubble(< 2.48,  0.96, -0.30>, 0.60, <0.65, 0.96, 1.00>)
AeroBubble(< 1.72,  1.28, -0.75>, 0.23, <0.68, 0.99, 0.88>)
AeroBubble(< 2.68, -0.86, -0.60>, 0.44, <0.52, 0.92, 0.98>)
AeroBubble(< 1.88, -1.08, -0.92>, 0.19, <0.60, 0.98, 0.84>)

// Delicate depth bubbles floating in the background
AeroBubble(<-0.85,  1.22,  0.35>, 0.17, <0.75, 0.97, 1.00>)
AeroBubble(< 0.58, -1.16,  0.10>, 0.20, <0.58, 0.96, 0.90>)
AeroBubble(< 0.95,  0.42,  0.85>, 0.26, <0.68, 0.95, 1.00>)
AeroBubble(<-0.95, -0.52,  0.75>, 0.24, <0.55, 0.95, 0.86>)
