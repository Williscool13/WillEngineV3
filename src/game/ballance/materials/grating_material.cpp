//
// Created by William on 2026-12-05.
//

#include "grating_material.h"

#include "assets/resources/material/material_type.h"

namespace Ballance
{
void RegisterMaterialTypes(Assets::MaterialTypeRegistry& types)
{
    types.Register(Assets::DescribeMaterialType<GratingMaterial>("Grating", MATERIAL_TYPE_GRATING, "grating_lit"_sid, MATERIAL_OPACITY_GRATING));
}
}
