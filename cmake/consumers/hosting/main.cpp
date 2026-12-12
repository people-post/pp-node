#include "node/hosting/NodeMeshServices.h"

#include <cstdio>

int main() {
  pp::mesh::MeshHostConfig host;
  const pp::core::MeshConfig mesh;
  pp::node::ApplyNodeHosting(host, mesh, /*node_role=*/true);
  std::printf("pp-node consumer: hosting alone\n");
  return 0;
}
