#include "cyclonev.h"

#include <pybind11/pybind11.h>
#include <pybind11/stl.h>

#include <cctype>
#include <string>
#include <vector>

namespace py = pybind11;
using mistral::CycloneV;

namespace {
  std::vector<const CycloneV::Model *> get_models()
  {
    std::vector<const CycloneV::Model *> res;
    for(const auto *m = CycloneV::models; m->name; m++)
      res.push_back(m);
    return res;
  }

  std::string package_name(const CycloneV::Model &m)
  {
    const auto &pkg = CycloneV::package_infos[m.package];
    return char(toupper(pkg.type)) + std::to_string(pkg.width_in_mm);
  }

  std::vector<std::string> pos_get_bels(const CycloneV &cv, int x, int y)
  {
    CycloneV::xycoords pos(x, y);
    std::vector<std::string> res;
    for(auto p : cv.gpio_get_pos())
      if(p.v == pos.v)
        res.push_back(CycloneV::block_type_names[CycloneV::GPIO]);
    for(auto p : cv.dqs16_get_pos())
      if(p.v == pos.v)
        res.push_back(CycloneV::block_type_names[CycloneV::DQS16]);
    for(auto bt : cv.pos_get_bels(pos))
      res.push_back(CycloneV::block_type_names[bt]);
    return res;
  }
}

PYBIND11_MODULE(pymistral, m)
{
  py::class_<CycloneV> cv(m, "CycloneV");

  py::class_<CycloneV::Model>(cv, "Model")
    .def_property_readonly("name",    [](const CycloneV::Model &m) { return m.name; })
    .def_property_readonly("die",     [](const CycloneV::Model &m) { return m.variant.die.name; })
    .def_property_readonly("variant", [](const CycloneV::Model &m) { return m.variant.name; })
    .def_property_readonly("package", package_name)
    .def_readonly("temperature", &CycloneV::Model::temperature)
    .def_readonly("speed",       &CycloneV::Model::speed)
    .def_readonly("speed_grade", &CycloneV::Model::speed_grade);

  cv.def(py::init([](const std::string &model) {
      auto *res = CycloneV::get_model(model);
      if(!res) throw py::value_error("unknown model " + model);
      return std::unique_ptr<CycloneV>(res);
    }))
    .def_static("models", get_models, py::return_value_policy::reference)
    .def("get_tile_sx", &CycloneV::get_tile_sx)
    .def("get_tile_sy", &CycloneV::get_tile_sy)
    .def("pos_get_bels", pos_get_bels);
}
