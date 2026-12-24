<!-- SPDX-License-Identifier: AGPL-3.0-only -->
# Material Simulator 7.0 (`pe_physics_mat`) Integration for Driving Simulator

This strictly additive, zero-breakage header (`include/pe_physics_mat/drivesim_bridge.h`) brings validated multiphysics models from `progressiveengine-org/material-simulator` (7.0, 100/100 V&V 5.0 verified) into `driving-simulator.cpp`:

- **WLF Viscoelastic Asphalt & Frost-Thaw Convoy Rutting** (`evaluateAsphaltPass`, `evaluateFrostHeaveRoad`, `evaluateHeavyConvoyRoadDamage`)
- **Ogden-Mullins Tire Tread Rubber Grip** (`evaluateTireRubberGrip`)
- **Ventilated / Carbon-Ceramic Brake Rotor Thermal Fade & Cracks** (`stepBrakeDiscThermal`)
- **Frontal Crash-Box Accordion Buckling** (`evaluateFrontalCrashRail`)
- **ISO 6336 Gearbox Tooth Shear & Differential Contact** (`evaluateDifferentialLoad`, `evaluateGearboxToothStress`)
- **Deformable & Collapsing Bridge Deck Tire Coupling** (`evaluateBridgeDeckContact`)
