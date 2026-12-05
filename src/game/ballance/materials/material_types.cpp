//
// Created by William on 2026-12-05.
//

#include "material_types.h"

#include "chain_link_material.h"
#include "grating_material.h"
#include "assets/resources/material/material_type.h"

namespace Ballance
{
void RegisterMaterialTypes(Assets::MaterialTypeRegistry& types)
{
    types.Register(Assets::DescribeMaterialType<GratingMaterial>("Grating", MATERIAL_TYPE_GRATING, "grating_lit"_sid, MATERIAL_OPACITY_GRATING));
    types.Register(Assets::DescribeMaterialType<ChainLinkMaterial>("ChainLink", MATERIAL_TYPE_CHAIN_LINK, "chain_link_lit"_sid, MATERIAL_OPACITY_CHAIN_LINK));
}
}
