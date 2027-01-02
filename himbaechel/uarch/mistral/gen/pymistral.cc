#include "cyclonev.h"

#include <pybind11/pybind11.h>
#include <pybind11/stl.h>

#include <algorithm>
#include <cctype>
#include <map>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

namespace py = pybind11;
using mistral::CycloneV;

namespace {
std::vector<const CycloneV::Model *> get_models()
{
    std::vector<const CycloneV::Model *> res;
    for (const auto *m = CycloneV::models; m->name; m++)
        res.push_back(m);
    return res;
}

std::string package_name(const CycloneV::Model &m)
{
    const auto &pkg = CycloneV::package_infos[m.package];
    return char(toupper(pkg.type)) + std::to_string(pkg.width_in_mm);
}

std::vector<const CycloneV::pin_info_t *> get_io_pins(const CycloneV::Model &m)
{
    std::vector<const CycloneV::pin_info_t *> res;
    const auto *pins = m.variant.die.packages[m.package]->pins;
    for (int i = 0; i != CycloneV::package_infos[m.package].pin_count; i++)
        if (pins[i].pad != 0xffff && !(pins[i].flags & CycloneV::PIN_TYPE_MASK))
            res.push_back(pins + i);
    return res;
}

std::vector<std::string> pos_get_bels(const CycloneV &cv, int x, int y)
{
    CycloneV::xycoords pos(x, y);
    std::vector<std::string> res;
    for (auto p : cv.gpio_get_pos())
        if (p.v == pos.v)
            res.push_back(CycloneV::block_type_names[CycloneV::GPIO]);
    for (auto p : cv.dqs16_get_pos())
        if (p.v == pos.v)
            res.push_back(CycloneV::block_type_names[CycloneV::DQS16]);
    for (auto bt : cv.pos_get_bels(pos))
        res.push_back(CycloneV::block_type_names[bt]);
    return res;
}

std::vector<std::vector<std::vector<CycloneV::rnode_index>>> get_rnodes(const CycloneV &cv)
{
    std::vector<std::vector<std::vector<CycloneV::rnode_index>>> res(cv.get_tile_sx());
    for (auto &col : res)
        col.resize(cv.get_tile_sy());
    for (CycloneV::rnode_index ri = 0; ri != cv.rnode_index_count(); ri++)
        if (const auto *ro = cv.ri2ro(ri))
            res.at(ro->rc().x()).at(ro->rc().y()).push_back(ri);
    for (auto &col : res)
        for (auto &tile : col)
            std::sort(tile.begin(), tile.end(),
                      [&](CycloneV::rnode_index a, CycloneV::rnode_index b) { return cv.ri2rc(a) < cv.ri2rc(b); });
    return res;
}

std::string rnode_name(const CycloneV &cv, CycloneV::rnode_index ri)
{
    auto rc = cv.ri2rc(ri);
    return std::string(CycloneV::rnode_type_names[rc.t()]) + "[" + std::to_string(rc.z()) + "]";
}

// Sources of routing node, grouped by type of source node
std::map<std::string, std::vector<CycloneV::rnode_index>> rnode_sources(const CycloneV &cv, CycloneV::rnode_index ri)
{
    const auto *ro = cv.ri2ro(ri);
    if (!ro)
        throw py::index_error("unknown routing node");
    std::map<std::string, std::vector<CycloneV::rnode_index>> res;
    for (const auto *src = ro->sources_begin(); src != ro->sources_end(); src++)
        res[CycloneV::rnode_type_names[cv.ri2rc(*src).t()]].push_back(*src);
    return res;
}

std::set<std::tuple<std::string, int, bool>> get_all_pnodes_for_block(const CycloneV &cv, const std::string &block)
{
    // (port, pi, output)
    std::set<std::tuple<std::string, int, bool>> pnodes;
    auto bt = cv.block_type_lookup(block);
    auto all_p2r = cv.get_all_p2r();
    for (auto &entry : all_p2r) {
        if (entry.first.bt() != bt)
            continue;
        pnodes.emplace(CycloneV::port_type_names[entry.first.pt()], entry.first.pi(),
                       cv.ri2rc(entry.second).t() == CycloneV::GIN);
    }
    return pnodes;
}

std::optional<CycloneV::rnode_index> port_to_rnode(const CycloneV &cv, int x, int y, const std::string &block, int bi,
                                                   const std::string &port, int pi)
{
    auto bt = cv.block_type_lookup(block);
    auto pt = cv.port_type_lookup(port);

    auto find = [&](CycloneV::pnode_coords pn) -> std::optional<CycloneV::rnode_index> {
        auto ri = cv.pnode_to_rnode(pn);
        if (ri >= cv.rnode_index_count() || !cv.ri2ro(ri))
            return std::nullopt;
        return ri;
    };

    CycloneV::pnode_coords pn(bt, x, y, pt, bi, pi);
    auto rnode = find(pn);
    if (rnode || bt != CycloneV::GPIO)
        return rnode;

    // GPIO can also be connected through the bypass of hard memory controller
    auto hmc = cv.p2p_to(pn);
    if (!hmc) {
        auto dests = cv.p2p_from(pn);
        if (!dests.empty())
            hmc = dests[0];
    }
    auto bypass = cv.hmc_get_bypass(hmc);
    return bypass ? find(bypass) : std::nullopt;
}

// Position and index of DQS16 associated with GPIO
std::optional<std::tuple<int, int, int>> gpio_to_dqs16(const CycloneV &cv, int x, int y, int bi)
{
    auto dqs = cv.p2p_to(CycloneV::pnode_coords(CycloneV::GPIO, x, y, CycloneV::PNONE, bi, -1));
    if (!dqs)
        return std::nullopt;
    return std::make_tuple(int(dqs.x()), int(dqs.y()), int(dqs.bi()));
}
} // namespace

PYBIND11_MODULE(pymistral, m)
{
    py::class_<CycloneV> cv(m, "CycloneV");

    py::class_<CycloneV::Model>(cv, "Model")
            .def_property_readonly("name", [](const CycloneV::Model &m) { return m.name; })
            .def_property_readonly("die", [](const CycloneV::Model &m) { return m.variant.die.name; })
            .def_property_readonly("variant", [](const CycloneV::Model &m) { return m.variant.name; })
            .def_property_readonly("package", package_name)
            .def_property_readonly("io_pins", get_io_pins, py::return_value_policy::reference)
            .def_readonly("temperature", &CycloneV::Model::temperature)
            .def_readonly("speed", &CycloneV::Model::speed)
            .def_readonly("speed_grade", &CycloneV::Model::speed_grade);

    py::class_<CycloneV::pin_info_t>(cv, "pin_info_t")
            .def_readonly("name", &CycloneV::pin_info_t::name)
            .def_readonly("function", &CycloneV::pin_info_t::function)
            .def_readonly("bank", &CycloneV::pin_info_t::io_block)
            .def_readonly("flags", &CycloneV::pin_info_t::flags)
            .def_property_readonly("io_x",
                                   [](const CycloneV::pin_info_t &p) { return CycloneV::xycoords(p.pad & 0x3fff).x(); })
            .def_property_readonly("io_y",
                                   [](const CycloneV::pin_info_t &p) { return CycloneV::xycoords(p.pad & 0x3fff).y(); })
            .def_property_readonly("io_z", [](const CycloneV::pin_info_t &p) { return p.pad >> 14; });

    cv.def(py::init([](const std::string &model) {
          auto *res = CycloneV::get_model(model);
          if (!res)
              throw py::value_error("unknown model " + model);
          return std::unique_ptr<CycloneV>(res);
      }))
            .def_static("models", get_models, py::return_value_policy::reference)
            .def("get_tile_sx", &CycloneV::get_tile_sx)
            .def("get_tile_sy", &CycloneV::get_tile_sy)
            .def("pos_get_bels", pos_get_bels)
            .def("get_rnodes", get_rnodes)
            .def("rnode_name", rnode_name)
            .def("rnode_sources", rnode_sources)
            .def("port_to_rnode", port_to_rnode)
            .def("gpio_to_dqs16", gpio_to_dqs16)
            .def("get_all_pnodes_for_block", get_all_pnodes_for_block);
}
