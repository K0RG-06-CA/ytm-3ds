// Authentic 2000s Frutiger Aero Aurora & Refractive Glass Bubbles Scene (POV-Ray 3.7)
#version 3.7;
global_settings {
  assumed_gamma 1.0
  max_trace_level 10
}

camera {
  location <0, 0.2, -5.2>
  look_at  <0, 0.0, 0>
  angle 48
  right x * image_width / image_height
}

// Bright sky softbox key light + fresh emerald-cyan fill
light_source { <-4, 6, -6> color rgb <1.15, 1.25, 1.35> }
light_source { <5, -3, -4> color rgb <0.35, 0.95, 0.75> }
light_source { <0, 8, 2>   color rgb <0.9, 1.0, 1.1> }

// Luminous Frutiger Aero sky dome (deep ocean blue -> vivid sky cyan -> spring emerald glow)
sky_sphere {
  pigment {
    gradient y
    color_map {
      [0.00 color rgb <0.03, 0.22, 0.45>]
      [0.28 color rgb <0.04, 0.46, 0.78>]
      [0.52 color rgb <0.22, 0.76, 0.96>]
      [0.72 color rgb <0.52, 0.92, 0.88>]
      [0.88 color rgb <0.28, 0.84, 0.62>]
      [1.00 color rgb <0.06, 0.34, 0.58>]
    }
    scale 2
    translate -y
  }
}

// Sweeping translucent Vista/Win7 Aurora glass wave ribbons
#declare AuroraMat1 = material {
  texture {
    pigment {
      gradient x
      color_map {
        [0.0 color rgbt <0.05, 0.65, 0.98, 0.68>]
        [0.45 color rgbt <0.35, 0.95, 0.92, 0.52>]
        [0.75 color rgbt <0.55, 0.98, 0.68, 0.58>]
        [1.0 color rgbt <0.10, 0.55, 0.90, 0.75>]
      }
      scale 8
      translate -4*x
    }
    finish {
      ambient 0.35
      diffuse 0.55
      specular 0.9
      roughness 0.03
      reflection { 0.08, 0.45 fresnel on }
    }
  }
  interior { ior 1.33 }
}

// Smooth curved glass wave backdrop
isosurface {
  function { y - 0.55 * sin(x * 0.65 + 0.4) * cos(z * 0.35) + 0.9 }
  contained_by { box { <-6, -2.5, 0.5>, <6, 2.5, 5.5> } }
  accuracy 0.005
  max_gradient 2.5
  material { AuroraMat1 }
  rotate <14, -8, -10>
  translate <0, -0.35, 1.2>
}

// Second higher luminous cyan ribbon
isosurface {
  function { y - 0.42 * cos(x * 0.55 - 0.8) - 0.65 }
  contained_by { box { <-6, -2.0, 1.5>, <6, 2.5, 6.0> } }
  accuracy 0.005
  max_gradient 2.2
  material {
    texture {
      pigment { color rgbt <0.72, 0.96, 1.0, 0.72> }
      finish {
        ambient 0.45
        diffuse 0.4
        specular 1.0
        roughness 0.02
        reflection { 0.1, 0.55 fresnel on }
      }
    }
    interior { ior 1.38 }
  }
  rotate <-10, 6, 12>
  translate <0, 0.45, 2.0>
}

// Physically raytraced refractive glass bubbles / water droplets
#macro AeroBubble(Pos, Rad)
  sphere {
    Pos, Rad
    texture {
      pigment { color rgbt <0.85, 0.97, 1.0, 0.84> }
      finish {
        ambient 0.08
        diffuse 0.12
        phong 1.4
        phong_size 140
        specular 1.0
        roughness 0.012
        reflection { 0.08, 0.88 fresnel on }
      }
    }
    interior {
      ior 1.45
      fade_distance Rad * 2.5
      fade_power 2
      fade_color <0.55, 0.92, 1.0>
    }
  }
#end

AeroBubble(<-2.15,  0.95, -0.6>, 0.46)
AeroBubble(<-1.55,  0.55, -0.9>, 0.20)
AeroBubble(< 2.20,  0.85, -0.3>, 0.58)
AeroBubble(< 1.55,  1.25, -0.8>, 0.22)
AeroBubble(< 2.55, -0.75, -0.7>, 0.38)
AeroBubble(<-2.40, -0.88, -0.4>, 0.34)
AeroBubble(< 0.45, -1.05, -0.9>, 0.18)
AeroBubble(<-0.75,  1.15, -0.5>, 0.16)
AeroBubble(< 1.05, -0.45,  0.2>, 0.28)
