/*
 * Copyright (C) 2015 Open Source Robotics Foundation
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 *
*/

#include "gz/transport/NetUtils.hh"
#include "gtest/gtest.h"

using namespace gz;

//////////////////////////////////////////////////
/// \brief Check the hostname() function.
TEST(NetUtilsTest, hostname)
{
  EXPECT_FALSE(transport::hostname().empty());
}

//////////////////////////////////////////////////
/// \brief Check the username() function.
TEST(NetUtilsTest, username)
{
  EXPECT_TRUE(!transport::username().empty());
}

//////////////////////////////////////////////////
<<<<<<< HEAD
int main(int argc, char **argv)
{
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
=======
/// \brief Check the isPrivateIP() function.
TEST(NetUtilsTest, isPrivateIP)
{
  // 10.0.0.0/8 (RFC 1918)
  EXPECT_TRUE(transport::isPrivateIP("10.0.0.0"));
  EXPECT_TRUE(transport::isPrivateIP("10.0.0.1"));
  EXPECT_TRUE(transport::isPrivateIP("10.255.255.255"));
  EXPECT_FALSE(transport::isPrivateIP("9.255.255.255"));
  EXPECT_FALSE(transport::isPrivateIP("11.0.0.0"));

  // 172.16.0.0/12 (RFC 1918)
  EXPECT_FALSE(transport::isPrivateIP("172.15.255.255"));
  EXPECT_TRUE(transport::isPrivateIP("172.16.0.0"));
  EXPECT_TRUE(transport::isPrivateIP("172.17.0.1"));
  EXPECT_TRUE(transport::isPrivateIP("172.31.255.255"));
  EXPECT_FALSE(transport::isPrivateIP("172.32.0.0"));

  // 192.168.0.0/16 (RFC 1918)
  EXPECT_FALSE(transport::isPrivateIP("192.167.255.255"));
  EXPECT_TRUE(transport::isPrivateIP("192.168.0.0"));
  EXPECT_TRUE(transport::isPrivateIP("192.168.1.1"));
  EXPECT_TRUE(transport::isPrivateIP("192.168.255.255"));
  EXPECT_FALSE(transport::isPrivateIP("192.169.0.0"));

  // 169.254.0.0/16 (RFC 3927 link-local)
  EXPECT_FALSE(transport::isPrivateIP("169.253.255.255"));
  EXPECT_TRUE(transport::isPrivateIP("169.254.0.0"));
  EXPECT_TRUE(transport::isPrivateIP("169.254.169.254"));
  EXPECT_TRUE(transport::isPrivateIP("169.254.255.255"));
  EXPECT_FALSE(transport::isPrivateIP("169.255.0.0"));

  // Public, loopback, and invalid inputs
  EXPECT_FALSE(transport::isPrivateIP("8.8.8.8"));
  EXPECT_FALSE(transport::isPrivateIP("1.1.1.1"));
  EXPECT_FALSE(transport::isPrivateIP("127.0.0.1"));
  EXPECT_FALSE(transport::isPrivateIP("192.168"));
  EXPECT_FALSE(transport::isPrivateIP("192.168.1.999"));
  EXPECT_FALSE(transport::isPrivateIP("not_an_ip"));
  EXPECT_FALSE(transport::isPrivateIP(""));
  EXPECT_FALSE(transport::isPrivateIP(nullptr));
>>>>>>> ad1db2b (Add missing subnet to isPrivateIP function (#1031))
}
